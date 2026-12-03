/**
 * @file applet_http_test.cpp
 * @brief Host tests for the "http" applet: one request per serve(), over a scripted host.
 *
 * The applet source is compiled into this test, so serve() is called directly. The
 * transport, the indicator, the link and the applet dispatcher are the fake host's
 * scripted state (applet_fake_host.h). Covers the request cycle, the LED side effect,
 * the hand-off to the other applets and the log lines.
 */
#include <doctest.h>

#include <cstring>
#include <string>

#include "applet_fake_host.h"
#include "http/http_applet.cpp"
#include "web/assets/not_found_page.h"

namespace {

/// Queue one request that the next serve() takes off the transport on @p conn.
void expect(const char* path, int conn, AppletRequestInfo info)
{
    REQUIRE(fake_host::s.inbound_count < 8);
    if (info.method[0] == '\0')
        std::strcpy(info.method, "GET");
    fake_host::State::Inbound& in = fake_host::s.inbound[fake_host::s.inbound_count++];
    in.path = path;
    in.conn = conn;
    in.info = info;
}

AppletRequestInfo get_info()
{
    AppletRequestInfo info{};
    std::strcpy(info.method, "GET");
    return info;
}

/// Request info for a PUT, as the transport fills it.
AppletRequestInfo put_info(const char* token, uint32_t length, bool accepted = true)
{
    AppletRequestInfo info{};
    std::strcpy(info.method, "PUT");
    std::strcpy(info.upload_token, token);
    info.content_length = length;
    info.body_accepted  = accepted ? 1 : 0;
    return info;
}

/// Clean fake state with the station IP set.
void fresh(const char* ip = "192.168.1.21")
{
    fake_host::reset();
    fake_host::s.ip_text = ip;
}

std::string body_of(int i)
{
    const fake_host::Reply& r = fake_host::reply(i);
    return std::string(r.body, r.len);
}

} // namespace

TEST_SUITE("applet_http") {

TEST_CASE("the applet is the web server entry: serve only, no claims")
{
    CHECK(applet_info.abi == APPLET_ABI);
    CHECK(std::strcmp(applet_info.name, "http") == 0);
    CHECK(applet_info.claims == nullptr);
    CHECK(applet_info.handle == nullptr);
    CHECK(applet_info.serve == serve);
}

TEST_CASE("an idle transport leaves the applet with nothing to do")
{
    fresh();
    CHECK(serve(fake_host::host()) == 0);
    CHECK(fake_host::s.reply_count == 0);
    CHECK(fake_host::s.led_sets == 0);
    CHECK(fake_host::s.dispatch_calls == 0);
}

TEST_CASE("GET / with no applet answering is the built-in 404 page")
{
    fresh();
    expect("/", 0, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.dispatch_calls == 1);   // "/" is the site's, so it was offered first
    CHECK(std::strcmp(fake_host::reply(0).status, "404 Not Found") == 0);
    CHECK(fake_host::s.led_sets == 0);
}

TEST_CASE("an api LED route drives the indicator and answers with the new state")
{
    fresh("10.0.0.5");
    expect("/api/led/on", 0, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.led_on == true);
    CHECK(fake_host::s.led_sets == 1);

    const fake_host::Reply& r = fake_host::reply(0);
    CHECK(std::strcmp(r.ctype, "application/json") == 0);
    CHECK(body_of(0) == "{\"ssid\":\"\",\"ip\":\"10.0.0.5\",\"uart\":460800,\"led\":1}");
}

TEST_CASE("toggle walks the indicator through both states")
{
    fresh();
    expect("/api/led/toggle", 1, get_info());
    expect("/api/led/toggle", 1, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.led_on == true);
    CHECK(body_of(0).find("\"led\":1") != std::string::npos);

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.led_on == false);
    CHECK(body_of(1).find("\"led\":0") != std::string::npos);
    CHECK(fake_host::reply(0).conn == 1);
    CHECK(fake_host::reply(1).conn == 1);
}

TEST_CASE("the reload-free page routes drive the LED and send the browser back to the site")
{
    fresh();
    expect("/led/toggle", 3, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.led_on == true);
    CHECK(std::strcmp(fake_host::reply(0).ctype, "text/html; charset=utf-8") == 0);
    CHECK(body_of(0).rfind("<!doctype html>", 0) == 0);
}

TEST_CASE("an unknown path is refused without disturbing the indicator")
{
    fresh();
    fake_host::s.led_on = true;
    expect("/ghost", 0, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.led_on == true);
    const fake_host::Reply& r = fake_host::reply(0);
    CHECK(std::strcmp(r.status, "404 Not Found") == 0);
    CHECK(std::strcmp(r.ctype, "text/html; charset=utf-8") == 0);
    CHECK(static_cast<unsigned char>(r.body[0]) == 0x1fu);
    CHECK(static_cast<unsigned char>(r.body[1]) == 0x8bu);
    CHECK(std::strcmp(r.enc, "gzip") == 0);
    CHECK(r.len == not_found_page::size);
}

TEST_CASE("routes are case sensitive")
{
    fresh();
    expect("/API/status", 0, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(std::strcmp(fake_host::reply(0).status, "404 Not Found") == 0);
    CHECK(fake_host::s.led_on == false);
}

TEST_CASE("each request is served on the connection it arrived on")
{
    fresh("192.168.1.21");
    expect("/ip", 2, get_info());
    expect("/api/status", 5, get_info());
    expect("/led/on", 0, get_info());

    for (int i = 0; i < 3; ++i)
        REQUIRE(serve(fake_host::host()) == 1);

    CHECK(fake_host::reply(0).conn == 2);
    CHECK(std::strcmp(fake_host::reply(0).ctype, "text/plain; charset=utf-8") == 0);
    CHECK(body_of(0) == "192.168.1.21");
    CHECK(fake_host::reply(1).conn == 5);
    CHECK(std::strcmp(fake_host::reply(1).ctype, "application/json") == 0);
    CHECK(fake_host::reply(2).conn == 0);
    CHECK(std::strcmp(fake_host::reply(2).ctype, "text/html; charset=utf-8") == 0);
}

TEST_CASE("the served path is logged with its outcome")
{
    fresh();
    expect("/ip", 1, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    REQUIRE(fake_host::s.log_count == 1);
    CHECK(std::strcmp(fake_host::last_log(), "GET /ip -> served (fwd-host=-, real-ip=-)") == 0);
}

TEST_CASE("the log names the original client from proxy headers")
{
    fresh();
    AppletRequestInfo info = get_info();
    std::strcpy(info.forwarded_host, "public.example.com");
    std::strcpy(info.real_ip, "203.0.113.7");
    expect("/ip", 3, info);

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(std::strcmp(fake_host::last_log(),
                      "GET /ip -> served (fwd-host=public.example.com, "
                      "real-ip=203.0.113.7)") == 0);
}

TEST_CASE("a transport that cannot send is reported, not hidden")
{
    fresh();
    fake_host::s.respond_ok = false;
    expect("/", 4, get_info());

    CHECK(serve(fake_host::host()) == 1);       // the request was still handled
    CHECK(std::strcmp(fake_host::last_log(),
                      "GET / -> send failed (fwd-host=-, real-ip=-)") == 0);
}

TEST_CASE("the router's own GET routes are never offered to the other applets")
{
    fresh();
    fake_host::s.dispatch_answers = true;     // would answer anything it is offered
    expect("/api/status", 0, get_info());
    expect("/led/on", 0, get_info());
    expect("/ip", 0, get_info());

    for (int i = 0; i < 3; ++i)
        REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.dispatch_calls == 0);
    CHECK(fake_host::s.led_on == true);
}

TEST_CASE("a GET the router does not own is offered to the other applets first")
{
    fresh();
    fake_host::s.dispatch_answers = true;
    expect("/cat.jpg", 5, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.dispatch_calls == 1);
    CHECK(fake_host::s.offer.conn == 5);
    CHECK(std::strcmp(fake_host::s.offer.method, "GET") == 0);
    CHECK(std::strcmp(fake_host::s.offer.path, "/cat.jpg") == 0);
    REQUIRE(fake_host::s.reply_count == 1);
    CHECK(fake_host::reply(0).conn == 5);
    CHECK(body_of(0) == "applet");
    CHECK(std::strcmp(fake_host::last_log(),
                      "GET /cat.jpg -> served by applet (fwd-host=-, real-ip=-)") == 0);
}

TEST_CASE("when no applet claims a GET, the router answers the 404 page")
{
    fresh();
    fake_host::s.dispatch_answers = false;
    expect("/ghost", 0, get_info());

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.dispatch_calls == 1);
    CHECK(std::strcmp(fake_host::reply(0).status, "404 Not Found") == 0);
    CHECK(fake_host::reply(0).len == not_found_page::size);
}

TEST_CASE("applets see the upload fields of a PUT as the transport parsed them")
{
    fresh();
    fake_host::s.dispatch_answers = true;
    AppletRequestInfo info = put_info("s3cret", 12);
    std::strcpy(info.forwarded_host, "public.example.com");
    expect("/fs/apps/hello.bin", 2, info);

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.dispatch_calls == 1);
    CHECK(fake_host::s.offer.conn == 2);
    CHECK(std::strcmp(fake_host::s.offer.method, "PUT") == 0);
    CHECK(std::strcmp(fake_host::s.offer.path, "/fs/apps/hello.bin") == 0);
    CHECK(std::strcmp(fake_host::s.offer.token, "s3cret") == 0);
    CHECK(fake_host::s.offer.content_length == 12);
    CHECK(fake_host::s.offer.body_accepted == 1);
    CHECK(std::strcmp(fake_host::s.offer.forwarded_host, "public.example.com") == 0);
    CHECK(fake_host::s.led_sets == 0);          // a write never touches the indicator
}

TEST_CASE("a body the transport did not keep reaches the applets as body_accepted = 0")
{
    fresh();
    fake_host::s.dispatch_answers = true;
    expect("/flash/a.txt", 1, put_info("s3cret", 5, false));

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(fake_host::s.offer.body_accepted == 0);
    CHECK(fake_host::s.body_reads == 0);        // the http applet never reads a body itself
}

TEST_CASE("a non-GET that no applet takes is answered 404 with the request")
{
    fresh();
    fake_host::s.dispatch_answers = false;
    expect("/fs/x.txt", 0, put_info("s3cret", 5));

    REQUIRE(serve(fake_host::host()) == 1);
    CHECK(std::strcmp(fake_host::reply(0).status, "404 Not Found") == 0);
    CHECK(body_of(0) == "no applet serves PUT /fs/x.txt\n");
    CHECK(std::strcmp(fake_host::last_log(), "PUT /fs/x.txt -> 404 (no applet)") == 0);
}

TEST_CASE("a non-GET declined by every applet is 404, not a route")
{
    fresh();
    fake_host::s.dispatch_answers = false;
    expect("/api/led/on", 0, get_info());            // a GET the router owns
    expect("/api/led/on", 1, put_info("", 0));       // a PUT to the same path

    REQUIRE(serve(fake_host::host()) == 1);          // GET: the route answers
    REQUIRE(serve(fake_host::host()) == 1);          // PUT: applets decline, no route for it
    CHECK(fake_host::s.dispatch_calls == 1);
    CHECK(fake_host::s.led_on == true);
    CHECK(std::strcmp(fake_host::reply(1).status, "404 Not Found") == 0);
}

} // TEST_SUITE
