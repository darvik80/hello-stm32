//------------------------------------------------------------------------------
/**
 * @file esp_at_test.cpp
 * @brief Host tests for the hardware-free ESP-AT codec (esp_at.*).
 *
 * The same esp_at.cpp is compiled into the STM32 hello_rtos image, so these tests
 * exercise exactly the bytes the target runs.
 */
#include <doctest.h>

#include <cstdio>
#include <cstring>

#include "esp-at/esp_at.h"
#include "esp-at/esp_at_ipd.h"

using Kind = EspAt::Kind;
using Line = EspAt::Line;

namespace {

// Push a byte stream through the assembler, remembering the last completed line,
// its classification and how many lines were produced.
struct Collector {
    EspAt     a;
    Kind      last = Kind::Other;
    int       last_arg = -1;
    int       lines = 0;
    char      saved[EspAt::kCapacity + 1];
    uint16_t  saved_len = 0;

    void push(const char* s)
    {
        Line l{};
        for (; *s; ++s) {
            if (a.feed(*s, l)) {
                ++lines;
                last = EspAt::classify(l, &last_arg);
                saved_len = l.len;
                std::memcpy(saved, l.data, l.len);
                saved[l.len] = '\0';
            }
        }
    }
};

// Classify a literal line the way the module would have delivered it.
Kind kind_of(const char* text, int* arg = nullptr)
{
    Line l{ text, static_cast<uint16_t>(std::strlen(text)) };
    return EspAt::classify(l, arg);
}

// What the parser's HTTP sink last saw, plus how many heads it delivered.
struct HeadSeen {
    int      calls    = 0;
    int      conn     = -1;
    char     first[128] = {};
    char     token[64]  = {};
    uint32_t length   = 0;
    bool     accepted = false;
};

void copy_view(char* dst, size_t cap, etl::string_view v)
{
    const size_t n = (v.size() < cap - 1) ? v.size() : cap - 1;
    std::memcpy(dst, v.data(), n);
    dst[n] = '\0';
}

void on_head(int conn, const HttpHead& head, void* ctx)
{
    HeadSeen& s = *static_cast<HeadSeen*>(ctx);
    ++s.calls;
    s.conn     = conn;
    copy_view(s.first, sizeof s.first, head.first_line);
    copy_view(s.token, sizeof s.token, head.upload_token);
    s.length   = head.content_length;
    s.accepted = head.body_accepted;
}

// Deliver one "+IPD,<conn>,<len>:" frame carrying @p len bytes of @p payload.
void send_frame(EspAtIpdParser& p, int conn, const char* payload, size_t len)
{
    char head[24];
    std::snprintf(head, sizeof head, "+IPD,%d,%u:", conn, static_cast<unsigned>(len));
    for (const char* s = head; *s; ++s) p.feed(static_cast<uint8_t>(*s));
    for (size_t i = 0; i < len; ++i) p.feed(static_cast<uint8_t>(payload[i]));
}

// Same, with the length taken from a NUL-terminated literal.
void send_text(EspAtIpdParser& p, int conn, const char* text)
{
    send_frame(p, conn, text, std::strlen(text));
}

} // namespace

TEST_SUITE("esp_at") {

TEST_CASE("http_request_target reports GET and PUT and nothing else")
{
    char method[8];
    char path[32];

    CHECK(EspAt::http_request_target("PUT /fs/a.txt HTTP/1.1", 22, method, sizeof method,
                                     path, sizeof path));
    CHECK(std::strcmp(method, "PUT") == 0);
    CHECK(std::strcmp(path, "/fs/a.txt") == 0);

    CHECK(EspAt::http_request_target("GET /x HTTP/1.1", 15, method, sizeof method,
                                     path, sizeof path));
    CHECK(std::strcmp(method, "GET") == 0);

    CHECK_FALSE(EspAt::http_request_target("DELETE /x HTTP/1.1", 18, method, sizeof method,
                                           path, sizeof path));
    CHECK_FALSE(EspAt::http_request_target("PUT", 3, method, sizeof method, path, sizeof path));
    CHECK_FALSE(EspAt::http_request_target("PUT /x HTTP/1.1", 15, method, 3, path, sizeof path));

    const char post[] = "POST /fs/format?confirm=ERASE HTTP/1.1";
    CHECK(EspAt::http_request_target(post, std::strlen(post), method,
                                     sizeof method, path, sizeof path));
    CHECK(std::strcmp(method, "POST") == 0);
    CHECK(std::strcmp(path, "/fs/format?confirm=ERASE") == 0);
    CHECK_FALSE(EspAt::http_request_target("POST /x HTTP/1.1", 15, method, 4, path, sizeof path));

    // http_get_path keeps its GET-only contract.
    CHECK_FALSE(EspAt::http_get_path("PUT /x HTTP/1.1", 15, path, sizeof path));
}

TEST_CASE("EspAtIpdParser hands a PUT head to the sink and keeps its body")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    const char req[] = "PUT /fs/a.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n"
                       "X-Upload-Token: tok123\r\n\r\nhello";
    send_frame(p, 1, req, sizeof req - 1);

    REQUIRE(seen.calls == 1);
    CHECK(seen.conn == 1);
    CHECK(std::strcmp(seen.first, "PUT /fs/a.txt HTTP/1.1") == 0);
    CHECK(std::strcmp(seen.token, "tok123") == 0);
    CHECK(seen.length == 5);
    CHECK(seen.accepted);
    CHECK(p.body_conn_id() == 1);
    CHECK(p.body_available() == 5);

    uint8_t out[16] = {};
    CHECK(p.read_body(out, sizeof out) == 5);
    CHECK(std::memcmp(out, "hello", 5) == 0);
    CHECK(p.body_pending() == 0);
}

TEST_CASE("a body split over later frames keeps its order, CRLF or bare LF")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    const char head[] = "PUT /fs/b.bin HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc";
    send_frame(p, 1, head, sizeof head - 1);
    send_frame(p, 1, "defghij", 7);

    REQUIRE(seen.accepted);
    uint8_t out[16] = {};
    CHECK(p.read_body(out, sizeof out) == 10);
    CHECK(std::memcmp(out, "abcdefghij", 10) == 0);
    CHECK(p.body_pending() == 0);

    EspAtIpdParser bare;
    bare.set_stream_conn_id(4);
    HeadSeen seen2;
    bare.set_http_sink(on_head, &seen2);
    const char lf[] = "PUT /fs/c HTTP/1.1\nContent-Length: 3\n\nxyz";
    send_frame(bare, 2, lf, sizeof lf - 1);
    REQUIRE(seen2.accepted);
    CHECK(bare.read_body(out, sizeof out) == 3);
    CHECK(std::memcmp(out, "xyz", 3) == 0);
}

TEST_CASE("a second body while one is held is refused and its bytes discarded")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    send_text(p, 1, "PUT /fs/c HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc");
    REQUIRE(seen.accepted);

    const char refused[] = "PUT /fs/d HTTP/1.1\r\nContent-Length: 4\r\n\r\nxxxx";
    send_frame(p, 2, refused, sizeof refused - 1);
    CHECK(seen.calls == 2);
    CHECK(seen.conn == 2);
    CHECK_FALSE(seen.accepted);

    send_frame(p, 1, "defghij", 7);
    CHECK(p.body_available() == 10);
    uint8_t out[16] = {};
    CHECK(p.read_body(out, sizeof out) == 10);
    CHECK(std::memcmp(out, "abcdefghij", 10) == 0);   // no "xxxx"
}

TEST_CASE("abort_body frees the body slot for the next upload")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    send_text(p, 1, "PUT /fs/e HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc");
    REQUIRE(seen.accepted);
    p.abort_body(1);
    CHECK(p.body_pending() == 0);
    CHECK(p.body_conn_id() == -1);

    const char next[] = "PUT /fs/f HTTP/1.1\r\nContent-Length: 2\r\n\r\nok";
    send_frame(p, 2, next, sizeof next - 1);
    CHECK(seen.accepted);
    uint8_t out[4] = {};
    CHECK(p.read_body(out, sizeof out) == 2);
    CHECK(std::memcmp(out, "ok", 2) == 0);
}

TEST_CASE("a GET carries no body and bytes past Content-Length are ignored")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    send_text(p, 1, "GET /ip HTTP/1.1\r\nHost: x\r\n\r\n");
    REQUIRE(seen.calls == 1);
    CHECK_FALSE(seen.accepted);
    CHECK(seen.length == 0);
    CHECK(p.body_pending() == 0);
    CHECK(p.body_conn_id() == -1);

    send_text(p, 1, "PUT /fs/g HTTP/1.1\r\nContent-Length: 2\r\n\r\nabcd");
    uint8_t out[8] = {};
    CHECK(p.read_body(out, sizeof out) == 2);
    CHECK(std::memcmp(out, "ab", 2) == 0);
    CHECK(p.body_pending() == 0);
}

TEST_CASE("a body larger than the ring counts what it had to drop")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    // Only reached when the driver does not hold bytes back (see the back-pressure test).
    constexpr size_t kExtra = 1000;
    char head[96];
    std::snprintf(head, sizeof head, "PUT /fs/h HTTP/1.1\r\nContent-Length: %u\r\n\r\n",
                  static_cast<unsigned>(EspAtIpdParser::kBodyCap + kExtra));
    send_text(p, 1, head);
    REQUIRE(seen.accepted);

    static char bulk[EspAtIpdParser::kBodyCap + kExtra];
    std::memset(bulk, 'x', sizeof bulk);
    send_frame(p, 1, bulk, sizeof bulk);

    CHECK(p.body_dropped() == kExtra);
    CHECK(p.body_pending() == EspAtIpdParser::kBodyCap);
    static uint8_t out[EspAtIpdParser::kBodyCap];
    CHECK(p.read_body(out, sizeof out) == EspAtIpdParser::kBodyCap);
    CHECK(p.body_pending() == 0);
}

TEST_CASE("a full body ring reports body_full until the reader makes room")
{
    EspAtIpdParser p;
    p.set_stream_conn_id(4);
    HeadSeen seen;
    p.set_http_sink(on_head, &seen);

    const size_t total = EspAtIpdParser::kBodyCap + 10;
    char head[96];
    std::snprintf(head, sizeof head, "PUT /fs/h HTTP/1.1\r\nContent-Length: %u\r\n\r\n",
                  static_cast<unsigned>(total));
    send_text(p, 1, head);
    REQUIRE(seen.accepted);

    static char bulk[EspAtIpdParser::kBodyCap];
    std::memset(bulk, 'x', sizeof bulk);
    send_frame(p, 1, bulk, sizeof bulk);
    CHECK(p.body_full());                    // ring full, 10 bytes still on the wire

    static uint8_t out[EspAtIpdParser::kBodyCap];
    CHECK(p.read_body(out, sizeof out) == EspAtIpdParser::kBodyCap);
    CHECK_FALSE(p.body_full());              // room again: the driver may move bytes
    CHECK(p.body_dropped() == 0);
}

TEST_CASE("line assembly drops blank separators and the terminating CR")
{
    Collector c;
    c.push("\r\nOK\r\n");
    CHECK(c.lines == 1);
    CHECK(c.last == Kind::Ok);
    CHECK(std::strcmp(c.saved, "OK") == 0);
    CHECK(c.saved_len == 2);

    c = Collector{};
    c.push("WIFI CONNECTED\r\nWIFI GOT IP\r\nOK\r\n");
    CHECK(c.lines == 3);
    CHECK(c.last == Kind::Ok);
    CHECK(std::strcmp(c.saved, "OK") == 0);

    c = Collector{};
    c.push("ERROR\r\n");
    CHECK(c.lines == 1);
    CHECK(c.last == Kind::Error);

    c = Collector{};
    c.push("\r\n\r\nOK\r\n");
    CHECK(c.lines == 1);

    // A lone CR inside a line is data; only the CR directly before LF is stripped.
    c = Collector{};
    c.push("A\rB\r\n");
    CHECK(c.lines == 1);
    CHECK(std::strcmp(c.saved, "A\rB") == 0);
}

TEST_CASE("an unterminated line stays pending")
{
    EspAt a;
    Line  l{};
    CHECK_FALSE(a.feed('O', l));
    CHECK_FALSE(a.feed('K', l));
    CHECK(a.pending() == 2);
    CHECK_FALSE(a.feed('\r', l));         // CR alone is not a terminator
    REQUIRE(a.feed('\n', l));
    CHECK(l.len == 2);
    CHECK(std::memcmp(l.data, "OK", 2) == 0);
    CHECK(a.pending() == 0);
}

TEST_CASE("reset discards a partial line")
{
    EspAt a;
    Line  l{};
    for (const char* p = "AT+CIFSR"; *p; ++p)
        a.feed(*p, l);
    REQUIRE(a.pending() > 0);

    a.reset();
    CHECK(a.pending() == 0);
    CHECK_FALSE(a.feed('\n', l));         // the dropped text never becomes a line
}

TEST_CASE("overflow resynchronizes on the next line")
{
    EspAt a;
    Line  l{};
    for (int i = 0; i < EspAt::kCapacity + 50; ++i)
        a.feed('x', l);
    CHECK(a.pending() < EspAt::kCapacity);   // the oversized line was dropped, never kept

    bool got_ok = false;
    for (const char* p = "\r\nOK\r\n"; *p; ++p)
        if (a.feed(*p, l) && EspAt::classify(l) == Kind::Ok)
            got_ok = true;
    CHECK(got_ok);
}

TEST_CASE("a line of exactly the capacity still parses")
{
    EspAt a;
    Line  l{};
    for (int i = 0; i < EspAt::kCapacity; ++i)
        a.feed('W', l);
    CHECK(a.pending() == EspAt::kCapacity);
    REQUIRE(a.feed('\n', l));
    CHECK(l.len == EspAt::kCapacity);
    CHECK(EspAt::classify(l) == Kind::Other);
}

TEST_CASE("classify maps the result lines the driver waits for")
{
    CHECK(kind_of("OK") == Kind::Ok);
    CHECK(kind_of("ERROR") == Kind::Error);
    CHECK(kind_of("FAIL") == Kind::Fail);
    CHECK(kind_of("WIFI CONNECTED") == Kind::WifiConnected);
    CHECK(kind_of("WIFI GOT IP") == Kind::WifiGotIP);
    CHECK(kind_of("> ") == Kind::Prompt);
    CHECK(kind_of("+IPD,5:hello") == Kind::Ipd);
    CHECK(kind_of("+CIPSTART:CONNECT") == Kind::CipStart);
    CHECK(kind_of("CONNECT,0") == Kind::Connect);
    CHECK(kind_of("CLOSED,0") == Kind::Closed);
}

TEST_CASE("classify refuses near misses")
{
    // Echo of the command sent must never be mistaken for its result.
    CHECK(kind_of("AT") == Kind::Other);
    CHECK(kind_of("OKAY") == Kind::Other);        // "OK" is matched exactly
    CHECK(kind_of("ERRORS") == Kind::Other);
    CHECK(kind_of("CONNECT") == Kind::Other);     // the comma is required
    CHECK(kind_of("") == Kind::Other);
    CHECK(kind_of("random text") == Kind::Other);
    CHECK(kind_of("+IPDX,5:x") == Kind::Ipd);     // prefix match; parse_ipd rejects
}

TEST_CASE("classify reports the +CWJAP status code")
{
    int arg = -1;
    CHECK(kind_of("+CWJAP:0", &arg) == Kind::CwJap);
    CHECK(arg == 0);
    CHECK(kind_of("+CWJAP:2", &arg) == Kind::CwJap);
    CHECK(arg == 2);
    CHECK(kind_of("+CWJAP:3", &arg) == Kind::CwJap);
    CHECK(arg == 3);                                // 3 = association fails
    CHECK(kind_of("+CWJAP:", &arg) == Kind::CwJap);
    CHECK(arg == 0);                                // no digits parse as 0
    arg = 7;
    CHECK(kind_of("OK", &arg) == Kind::Ok);
    CHECK(arg == -1);                               // non-CWJAP lines reset the out
}

TEST_CASE("frame appends CRLF and refuses to truncate a command")
{
    char buf[32];

    CHECK(EspAt::frame("AT", buf, sizeof buf) == 4);
    CHECK(std::memcmp(buf, "AT\r\n", 4) == 0);

    CHECK(EspAt::frame("AT+CWJAP=\"x\",\"y\"", buf, sizeof buf) == 18);
    CHECK(std::memcmp(buf, "AT+CWJAP=\"x\",\"y\"\r\n", 18) == 0);

    char exact[6];
    CHECK(EspAt::frame("ABCD", exact, sizeof exact) == 6);   // len == cap - 2

    char tiny[4];
    CHECK(EspAt::frame("AT+CWMODE=1", tiny, sizeof tiny) == 0);
    CHECK(EspAt::frame("ABCDE", tiny, sizeof tiny) == 0);    // one byte over

    char crlf[2];
    CHECK(EspAt::frame("", crlf, sizeof crlf) == 2);         // empty command = CRLF
    CHECK(std::memcmp(crlf, "\r\n", 2) == 0);
    CHECK(EspAt::frame("A", crlf, sizeof crlf) == 0);
}

TEST_CASE("starts_with compares only the prefix length")
{
    Line con{ "CONNECT,0", 9 };
    Line cls{ "CLOSED,0", 8 };
    CHECK(EspAt::starts_with(con, "CONNECT"));
    CHECK(EspAt::starts_with(con, "CONNECT,0"));
    CHECK(EspAt::starts_with(con, ""));
    CHECK_FALSE(EspAt::starts_with(cls, "CONNECT"));
    CHECK_FALSE(EspAt::starts_with(cls, "CLOSED,01"));  // longer than the line
}

TEST_CASE("parse_ipd reads both mux and single-connection headers")
{
    EspAt::Ipd p{};

    Line mux{ "+IPD,0,315:GET / HTTP/1.1", 25 };
    REQUIRE(EspAt::parse_ipd(mux, p));
    CHECK(p.conn_id == 0);
    CHECK(p.len == 315);
    CHECK(p.payload_len == 14);
    CHECK(std::memcmp(p.payload, "GET / HTTP/1.1", 14) == 0);

    Line single{ "+IPD,5:hello", 12 };
    REQUIRE(EspAt::parse_ipd(single, p));
    CHECK(p.conn_id == 0);                  // single-connection form has no id
    CHECK(p.len == 5);
    CHECK(p.payload_len == 5);

    Line wide{ "+IPD,12,4096:", 13 };
    REQUIRE(EspAt::parse_ipd(wide, p));
    CHECK(p.conn_id == 12);
    CHECK(p.len == 4096);
    CHECK(p.payload_len == 0);              // header only, payload on the next line

    Line partial{ "+IPD,0,20:GET /", 15 };
    REQUIRE(EspAt::parse_ipd(partial, p));
    CHECK(p.len == 20);                     // more bytes than this line carries
    CHECK(p.payload_len == 5);
}

TEST_CASE("parse_ipd rejects malformed headers")
{
    EspAt::Ipd p{};
    Line cases[] = {
        { "OK", 2 },
        { "+IPD", 4 },
        { "+IPD,", 5 },
        { "+IPD,5hello", 11 },               // no colon after the number
        { "+IPD,x,5:ab", 11 },               // non-numeric id
        { "+IPD,5,7", 8 },                   // colon missing
        { "+IPD,5,hello:x", 13 },            // non-numeric length
    };
    for (const Line& l : cases) {
        CAPTURE(l.data);
        CHECK_FALSE(EspAt::parse_ipd(l, p));
    }
}

TEST_CASE("http_get_path extracts only GET targets")
{
    char path[32];

    CHECK(EspAt::http_get_path("GET / HTTP/1.1", 14, path, sizeof path));
    CHECK(std::strcmp(path, "/") == 0);

    CHECK(EspAt::http_get_path("GET /led/on HTTP/1.1", 20, path, sizeof path));
    CHECK(std::strcmp(path, "/led/on") == 0);

    CHECK(EspAt::http_get_path("GET /a?b=c HTTP/1.1", 19, path, sizeof path));
    CHECK(std::strcmp(path, "/a?b=c") == 0);       // query kept verbatim

    CHECK(EspAt::http_get_path("GET /x\r", 6, path, sizeof path));
    CHECK(std::strcmp(path, "/x") == 0);           // a lone CR ends the target too

    CHECK_FALSE(EspAt::http_get_path("POST /x HTTP/1.1", 16, path, sizeof path));
    CHECK_FALSE(EspAt::http_get_path("GET", 3, path, sizeof path));
    CHECK_FALSE(EspAt::http_get_path("GET  HTTP/1.1", 13, path, sizeof path));
    CHECK_FALSE(EspAt::http_get_path("GET /x", 6, path, 0));   // nowhere to write
}

TEST_CASE("http_get_path truncates to the caller buffer")
{
    char tiny[4];
    CHECK(EspAt::http_get_path("GET /abcdef HTTP/1.1", 20, tiny, sizeof tiny));
    CHECK(std::strcmp(tiny, "/ab") == 0);

    char one[1];
    CHECK_FALSE(EspAt::http_get_path("GET /abcdef HTTP/1.1", 20, one, sizeof one));
}

TEST_CASE("cip_send_cmd announces the payload size")
{
    char cmd[48];

    CHECK(EspAt::cip_send_cmd(0, 315, cmd, sizeof cmd) == 16);
    CHECK(std::strcmp(cmd, "AT+CIPSEND=0,315") == 0);

    CHECK(EspAt::cip_send_cmd(5, 1024, cmd, sizeof cmd) == 17);
    CHECK(std::strcmp(cmd, "AT+CIPSEND=5,1024") == 0);

    char small[10];
    CHECK(EspAt::cip_send_cmd(4, 4096, small, sizeof small) == 0);
}

TEST_CASE("http_head frames a keep-alive-closing response header")
{
    char head[192];

    const char* want =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: 1234\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n\r\n";
    CHECK(EspAt::http_head("200 OK", "text/html; charset=utf-8", 1234, head, sizeof head)
          == std::strlen(want));
    CHECK(std::strcmp(head, want) == 0);

    REQUIRE(EspAt::http_head("404 Not Found", "text/plain; charset=utf-8", 0, head, sizeof head));
    CHECK(std::strstr(head, "HTTP/1.1 404 Not Found\r\n") == head);
    CHECK(std::strstr(head, "Content-Length: 0\r\n") != nullptr);

    char small[16];
    CHECK(EspAt::http_head("200 OK", "text/html", 1, small, sizeof small) == 0);
}

TEST_CASE("http_head adds Content-Encoding only when one is given")
{
    char head[192];
    const char* want =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Encoding: gzip\r\n"
        "Content-Length: 2683\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n\r\n";
    CHECK(EspAt::http_head("200 OK", "text/html; charset=utf-8", 2683, head, sizeof head, "gzip")
          == std::strlen(want));
    CHECK(std::strcmp(head, want) == 0);
    REQUIRE(EspAt::http_head("200 OK", "text/html; charset=utf-8", 2683, head, sizeof head));
    CHECK(std::strstr(head, "Content-Encoding") == nullptr);
}

} // TEST_SUITE