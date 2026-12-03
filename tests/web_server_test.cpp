//------------------------------------------------------------------------------
/**
 * @file web_server_test.cpp
 * @brief Host tests for the WebServer request cycle over a scripted transport.
 *
 * WebTransport, Led and applet::Dispatch are the seams the server depends on, so
 * fakes of each drive full request/response cycles - including the LED side effect
 * and the hand-off to applets - without a radio, a board or the RTOS. The applets
 * themselves are tested in applet_site_test.cpp and applet_store_test.cpp.
 */
#include <doctest.h>

#include <cstring>

#include "applet/applet_dispatch.h"
#include "led.h"
#include "log_stub.h"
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
        int         id = 0;
        const char* status = "";
        const char* ctype = "";
        const char* content_encoding = nullptr;
        uint32_t    len = 0;
        char        snippet[64] = {};   ///< Head of the body, for generated payloads.
    };

    bool open_result    = true;
    bool respond_result = true;
    uint32_t speed      = 460800;

    /// Queue one request that the next receive() hands out on @p conn_id.
    /// A request without a method is a GET, as the real transport reports it.
    void expect(const char* path, int conn_id, RequestInfo info = RequestInfo{})
    {
        REQUIRE(scripted_ < kScripted);
        if (info.method[0] == '\0')
            std::strcpy(info.method, "GET");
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

    int read_body(int, uint8_t*, size_t, uint32_t) override
    {
        ++body_reads_;
        return 0;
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

    bool respond_stream(int, const char*, const char*, const char*, uint32_t, BodyReader&) override
    {
        return false;   // the server itself never streams; applets do
    }

    uint32_t link_speed() const override { return speed; }

    int body_reads() const { return body_reads_; }

private:
    const char* paths_[kScripted] = {};
    int         ids_[kScripted]   = {};
    RequestInfo infos_[kScripted] = {};
    Reply       replies_[kLogged] = {};
    int         scripted_ = 0;
    int         popped_   = 0;
    int         logged_   = 0;
    int         opens_    = 0;
    int         body_reads_ = 0;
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

/**
 * @brief Stand-in for the running applets. Records what it was offered and answers
 *        every request it is offered, when asked to.
 */
class FakeApplets final : public applet::Dispatch {
public:
    FakeApplets(FakeTransport& t, bool answers) noexcept : transport_(t), answers_(answers) {}

    bool dispatch(const AppletRequest& req) override
    {
        ++calls;
        conn_id = req.conn_id;
        std::strncpy(method, req.method, sizeof method - 1);
        std::strncpy(path, req.path, sizeof path - 1);
        std::strncpy(token, req.upload_token, sizeof token - 1);
        std::strncpy(forwarded_host, req.forwarded_host, sizeof forwarded_host - 1);
        std::strncpy(real_ip, req.real_ip, sizeof real_ip - 1);
        content_length = req.content_length;
        body_accepted  = req.body_accepted;

        if (!answers_) return false;
        transport_.respond(req.conn_id, "200 OK", "text/plain; charset=utf-8", nullptr,
                           "applet", 6);
        return true;
    }

    int      calls = 0;
    int      conn_id = -1;
    char     method[8] = {};
    char     path[64] = {};
    char     token[64] = {};
    char     forwarded_host[64] = {};
    char     real_ip[64] = {};
    uint32_t content_length = 0;
    int      body_accepted = 0;

private:
    FakeTransport& transport_;
    bool           answers_;
};

/// Request info for a PUT, as the transport fills it.
RequestInfo put_info(const char* token, uint32_t length, bool accepted = true)
{
    RequestInfo info;
    std::strcpy(info.method, "PUT");
    std::strcpy(info.upload_token, token);
    info.content_length = length;
    info.body_accepted  = accepted;
    return info;
}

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

TEST_CASE("GET / without applets is the built-in 404 page")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/", 0);

    REQUIRE(server.serve_once("192.168.1.21"));
    CHECK(std::strcmp(t.reply(0).status, "404 Not Found") == 0);
    CHECK(led.set_calls() == 0);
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

TEST_CASE("the reload-free page routes drive the LED and send the browser back to the site")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    t.expect("/led/toggle", 3);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(led.on() == true);
    CHECK(std::strcmp(t.reply(0).ctype, "text/html; charset=utf-8") == 0);
    CHECK(std::strncmp(t.reply(0).snippet, "<!doctype html>", 15) == 0);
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
    t.expect("/api/status", 5);
    t.expect("/led/on", 0);

    for (int i = 0; i < 3; ++i)
        REQUIRE(server.serve_once("192.168.1.21"));

    CHECK(t.reply(0).id == 2);
    CHECK(std::strcmp(t.reply(0).ctype, "text/plain; charset=utf-8") == 0);
    CHECK(std::strcmp(t.reply(0).snippet, "192.168.1.21") == 0);
    CHECK(t.reply(1).id == 5);
    CHECK(std::strcmp(t.reply(1).ctype, "application/json") == 0);
    CHECK(t.reply(2).id == 0);
    CHECK(std::strcmp(t.reply(2).ctype, "text/html; charset=utf-8") == 0);
}

TEST_CASE("the served path is logged with its outcome")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);
    log_stub::reset();
    t.expect("/ip", 1);

    REQUIRE(server.serve_once("192.168.1.21"));
    CHECK(log_stub::count() == 1);
    CHECK(std::strstr(log_stub::last(), "GET /ip -> served (fwd-host=-, real-ip=-)") != nullptr);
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

TEST_CASE("the router's own GET routes are never offered to applets")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, true);             // would answer anything it is offered
    WebServer     server(t, led);
    server.set_dispatch(&applets);
    t.expect("/api/status", 0);
    t.expect("/led/on", 0);
    t.expect("/ip", 0);

    for (int i = 0; i < 3; ++i)
        REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(applets.calls == 0);
    CHECK(led.on() == true);
}

TEST_CASE("a GET the router does not own is offered to the applets first")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, true);
    WebServer     server(t, led);
    server.set_dispatch(&applets);
    log_stub::reset();
    t.expect("/cat.jpg", 5);

    REQUIRE(server.serve_once("192.168.1.21"));
    CHECK(applets.calls == 1);
    CHECK(applets.conn_id == 5);
    CHECK(std::strcmp(applets.method, "GET") == 0);
    CHECK(std::strcmp(applets.path, "/cat.jpg") == 0);
    REQUIRE(t.reply_count() == 1);
    CHECK(t.reply(0).id == 5);
    CHECK(std::strcmp(t.reply(0).snippet, "applet") == 0);
    CHECK(std::strstr(log_stub::last(), "GET /cat.jpg -> served by applet") != nullptr);
}

TEST_CASE("when no applet claims a GET, the router answers the 404 page")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, false);             // declines everything
    WebServer     server(t, led);
    server.set_dispatch(&applets);
    t.expect("/ghost", 0);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(applets.calls == 1);
    CHECK(std::strcmp(t.reply(0).status, "404 Not Found") == 0);
    CHECK(t.reply(0).len == not_found_page::size);
}

TEST_CASE("applets see the upload fields of a PUT as the transport parsed them")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, true);
    WebServer     server(t, led);
    server.set_dispatch(&applets);

    RequestInfo info = put_info("s3cret", 12);
    std::strcpy(info.forwarded_host, "public.example.com");
    t.expect("/fs/apps/hello.bin", 2, info);

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(applets.calls == 1);
    CHECK(applets.conn_id == 2);
    CHECK(std::strcmp(applets.method, "PUT") == 0);
    CHECK(std::strcmp(applets.path, "/fs/apps/hello.bin") == 0);
    CHECK(std::strcmp(applets.token, "s3cret") == 0);
    CHECK(applets.content_length == 12);
    CHECK(applets.body_accepted == 1);
    CHECK(std::strcmp(applets.forwarded_host, "public.example.com") == 0);
    CHECK(led.set_calls() == 0);                  // a write never touches the indicator
}

TEST_CASE("a body the transport did not keep reaches the applets as body_accepted = 0")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, true);
    WebServer     server(t, led);
    server.set_dispatch(&applets);
    t.expect("/flash/a.txt", 1, put_info("s3cret", 5, false));

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(applets.body_accepted == 0);
    CHECK(t.body_reads() == 0);                   // the server never reads a body itself
}

TEST_CASE("a non-GET that no applet takes is answered 404 with the request")
{
    FakeTransport t;
    FakeLed       led;
    WebServer     server(t, led);                 // no applets at all
    log_stub::reset();
    t.expect("/fs/x.txt", 0, put_info("s3cret", 5));

    REQUIRE(server.serve_once("10.0.0.5"));
    CHECK(std::strcmp(t.reply(0).status, "404 Not Found") == 0);
    CHECK(std::strcmp(t.reply(0).snippet, "no applet serves PUT /fs/x.txt\n") == 0);
    CHECK(std::strstr(log_stub::last(), "PUT /fs/x.txt -> 404 (no applet)") != nullptr);
}

TEST_CASE("a non-GET declined by every applet is 404, not a route")
{
    FakeTransport t;
    FakeLed       led;
    FakeApplets   applets(t, false);
    WebServer     server(t, led);
    server.set_dispatch(&applets);
    t.expect("/api/led/on", 0);                 // a GET the router owns
    t.expect("/api/led/on", 1, put_info("", 0)); // a PUT to the same path

    REQUIRE(server.serve_once("10.0.0.5"));     // GET: the route answers
    REQUIRE(server.serve_once("10.0.0.5"));     // PUT: applets decline, no route for it
    CHECK(applets.calls == 1);
    CHECK(led.on() == true);
    CHECK(std::strcmp(t.reply(1).status, "404 Not Found") == 0);
}

} // TEST_SUITE
