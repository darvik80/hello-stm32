// Host unit test for the hardware-free ESP-AT parser (esp_at.*). Build and run
// on the development machine with a host C++ compiler - no firmware, no board:
//
//   g++ -std=c++17 -Wall -Wextra -Isrc-rtos tests/esp_at_test.cpp src-rtos/esp_at.cpp -o /tmp/esp_at_test && /tmp/esp_at_test
//
// The same esp_at.cpp is compiled into the STM32 hello_rtos image, so this test
// exercises exactly the bytes the target will run.

#include "esp_at.h"

#include <cstdio>
#include <cstring>

using esp_at::Assembler;
using esp_at::Kind;
using esp_at::Line;

static int failures = 0;
static int checks   = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++checks;                                                              \
        if (!(cond)) {                                                         \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

// Push a byte stream through the assembler, remembering the last completed
// line, its classification and how many lines were produced.
struct Collector {
    Assembler a;
    Kind      last = Kind::Other;
    int       lastArg = -1;
    int       lines = 0;
    char      saved[Assembler::kCapacity];
    uint16_t  saved_len = 0;

    void push(const char* s)
    {
        Line l{};
        for (; *s; ++s) {
            if (a.feed(*s, l)) {
                ++lines;
                last = esp_at::classify(l, &lastArg);
                std::memcpy(saved, l.data, l.len);
                saved[l.len] = '\0';
                saved_len = l.len;
            }
        }
    }
};

int main()
{
    // --- line assembly --------------------------------------------------------
    Collector c;
    c.push("\r\nOK\r\n");
    CHECK(c.lines == 1);
    CHECK(c.last == Kind::Ok);
    CHECK(std::strcmp(c.saved, "OK") == 0);   // blank line skipped, CR stripped

    c = Collector{};
    c.push("WIFI CONNECTED\r\nWIFI GOT IP\r\nOK\r\n");
    CHECK(c.lines == 3);
    CHECK(c.last == Kind::Ok);

    c = Collector{};
    c.push("ERROR\r\n");
    CHECK(c.lines == 1 && c.last == Kind::Error);

    // A line delivered byte-by-byte with no trailing newline stays pending.
    {
        Assembler a;
        Line l{};
        CHECK(!a.feed('O', l));
        CHECK(!a.feed('K', l));
        CHECK(a.pending() == 2);
        CHECK(a.feed('\r', l) == false);
        CHECK(a.feed('\n', l));
        CHECK(l.len == 2 && std::memcmp(l.data, "OK", 2) == 0);
        CHECK(a.pending() == 0);
    }

    // Overflow must not wedge the parser: a very long unterminated line is
    // dropped and a following well-formed "OK" line is still recovered.
    {
        Assembler a;
        Line l{};
        for (int i = 0; i < Assembler::kCapacity + 50; ++i)
            a.feed('x', l);
        bool got_ok = false;
        const char* tail = "\r\nOK\r\n";
        for (const char* p = tail; *p; ++p)
            if (a.feed(*p, l) && esp_at::classify(l) == Kind::Ok)
                got_ok = true;
        CHECK(got_ok);
    }

    // --- classification -------------------------------------------------------
    {
        Line ok{ "OK", 2 };
        CHECK(esp_at::classify(ok) == Kind::Ok);

        Line err{ "ERROR", 5 };
        CHECK(esp_at::classify(err) == Kind::Error);

        Line gotip{ "WIFI GOT IP", 11 };
        CHECK(esp_at::classify(gotip) == Kind::WifiGotIP);

        Line conn{ "WIFI CONNECTED", 14 };
        CHECK(esp_at::classify(conn) == Kind::WifiConnected);

        Line prompt{ "> ", 2 };
        CHECK(esp_at::classify(prompt) == Kind::Prompt);

        Line ipd{ "+IPD,5:hello", 12 };
        CHECK(esp_at::classify(ipd) == Kind::Ipd);

        int arg = -1;
        Line cw0{ "+CWJAP:0", 8 };
        CHECK(esp_at::classify(cw0, &arg) == Kind::CwJap && arg == 0);

        Line cw2{ "+CWJAP:2", 8 };
        CHECK(esp_at::classify(cw2, &arg) == Kind::CwJap && arg == 2);

        Line cip{ "+CIPSTART:CONNECT", 17 };
        CHECK(esp_at::classify(cip) == Kind::CipStart);

        Line noise{ "random text", 11 };
        CHECK(esp_at::classify(noise, &arg) == Kind::Other && arg == -1);
    }

    // Echo of a command must not be mistaken for the result: "AT" is Other.
    {
        Line echo{ "AT", 2 };
        CHECK(esp_at::classify(echo) == Kind::Other);
    }

    // --- framing --------------------------------------------------------------
    {
        char buf[32];
        uint16_t n = esp_at::frame("AT", buf, sizeof buf);
        CHECK(n == 4 && std::memcmp(buf, "AT\r\n", 4) == 0);

        n = esp_at::frame("AT+CWJAP=\"x\",\"y\"", buf, sizeof buf);
        CHECK(n == 18 && std::memcmp(buf, "AT+CWJAP=\"x\",\"y\"\r\n", 18) == 0);

        // Does not fit: return 0.
        char tiny[4];
        CHECK(esp_at::frame("AT+CWMODE=1", tiny, sizeof tiny) == 0);

        // Exact fit (len == cap - 2).
        char exact[6];
        CHECK(esp_at::frame("ABCD", exact, sizeof exact) == 6);
    }

    // --- server events / IPD / HTTP request line ------------------------------
    {
        Line con{ "CONNECT,0", 9 };
        CHECK(esp_at::classify(con) == Kind::Connect);

        Line cls{ "CLOSED,0", 8 };
        CHECK(esp_at::classify(cls) == Kind::Closed);

        CHECK(esp_at::starts_with(con, "CONNECT"));
        CHECK(!esp_at::starts_with(con, "CLOSED"));
    }

    // +IPD mux form: id, declared length, and the payload on this line.
    {
        Line ipd{ "+IPD,0,315:GET / HTTP/1.1", 25 };
        esp_at::Ipd p{};
        CHECK(esp_at::parse_ipd(ipd, p));
        CHECK(p.conn_id == 0 && p.len == 315);
        CHECK(p.payload_len == 14 && std::memcmp(p.payload, "GET / HTTP/1.1", 14) == 0);
    }

    // +IPD single-connection form (no id) defaults conn_id to 0.
    {
        Line ipd{ "+IPD,5:hello", 12 };
        esp_at::Ipd p{};
        CHECK(esp_at::parse_ipd(ipd, p));
        CHECK(p.conn_id == 0 && p.len == 5);
        CHECK(p.payload_len == 5 && std::memcmp(p.payload, "hello", 5) == 0);
    }

    // Multi-digit connection id and length.
    {
        Line ipd{ "+IPD,12,4096:", 13 };
        esp_at::Ipd p{};
        CHECK(esp_at::parse_ipd(ipd, p));
        CHECK(p.conn_id == 12 && p.len == 4096 && p.payload_len == 0);
    }

    // Malformed headers are rejected.
    {
        Line non{ "OK", 2 };
        esp_at::Ipd p{};
        CHECK(!esp_at::parse_ipd(non, p));
    }
    {
        Line noc{ "+IPD,5hello", 11 };   // no colon after the number
        esp_at::Ipd p{};
        CHECK(!esp_at::parse_ipd(noc, p));
    }

    // HTTP request-line routing.
    {
        char path[32];
        CHECK(esp_at::http_get_path("GET / HTTP/1.1", 14, path, sizeof path)
              && std::strcmp(path, "/") == 0);
        CHECK(esp_at::http_get_path("GET /led/on HTTP/1.1", 20, path, sizeof path)
              && std::strcmp(path, "/led/on") == 0);
        // Query string kept verbatim.
        CHECK(esp_at::http_get_path("GET /a?b=c HTTP/1.1", 19, path, sizeof path)
              && std::strcmp(path, "/a?b=c") == 0);
        // Other methods are not served.
        CHECK(!esp_at::http_get_path("POST /x HTTP/1.1", 16, path, sizeof path));
        // Truncation to fit the caller buffer, still NUL-terminated.
        char tiny[4];
        CHECK(esp_at::http_get_path("GET /abcdef HTTP/1.1", 20, tiny, sizeof tiny)
              && std::strcmp(tiny, "/ab") == 0);
    }

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
