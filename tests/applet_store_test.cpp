/**
 * @file applet_store_test.cpp
 * @brief Host tests for the "store" applet: PUT uploads and POST format.
 *
 * The applet source is compiled into this test, so its functions are called directly.
 * Every refusal is checked to happen before the body is read or storage is touched.
 */
#include <doctest.h>

#include <cstring>
#include <string>

#include "applet_fake_host.h"
#include "store/store_applet.cpp"

namespace {

constexpr char kToken[] = "s3cret";

/// Request as the core passes it for a PUT or POST.
AppletRequest request(const char* method, const char* path, const char* token,
                      uint32_t length, bool accepted = true, int conn = 2)
{
    AppletRequest r{};
    r.conn_id        = conn;
    r.method         = method;
    r.path           = path;
    r.upload_token   = token;
    r.content_length = length;
    r.body_accepted  = accepted ? 1 : 0;
    r.forwarded_host = "";
    r.real_ip        = "";
    return r;
}

void setup(const char* token = kToken)
{
    fake_host::reset();
    std::strncpy(fake_host::s.upload_token, token, sizeof fake_host::s.upload_token - 1);
}

const char* status_of(int i)
{
    return fake_host::reply(i).status;
}

} // namespace

TEST_SUITE("applet_store") {

TEST_CASE("the applet describes itself and claims PUT and POST under the areas only")
{
    CHECK(applet_info.abi == APPLET_ABI);
    CHECK(std::strcmp(applet_info.name, "store") == 0);
    CHECK(applet_info.claims == claims);
    CHECK(applet_info.handle == handle);

    AppletRequest r = request("PUT", "/fs/a.txt", "", 1);
    CHECK(claims(&r));
    r.path = "/flash/apps/site.app";
    CHECK(claims(&r));
    r.method = "POST";
    r.path = "/flash/format?confirm=ERASE";
    CHECK(claims(&r));

    r.method = "GET";
    r.path = "/fs/a.txt";
    CHECK_FALSE(claims(&r));
    r.method = "PUT";
    r.path = "/api/status";
    CHECK_FALSE(claims(&r));
}

TEST_CASE("a PUT to /fs/ stores the body and answers 201 with the byte count")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello, card!"), 12);
    AppletRequest r = request("PUT", "/fs/apps/hello.bin", kToken, 12);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.begins == 1);
    CHECK(std::strcmp(fake_host::s.write_name, "apps/hello.bin") == 0);
    CHECK(fake_host::s.write_vol == static_cast<int>(APPLET_VOL_CARD));
    CHECK(fake_host::s.written_len == 12);
    CHECK(std::memcmp(fake_host::s.written, "hello, card!", 12) == 0);
    CHECK(fake_host::s.commits == 1);
    CHECK(fake_host::s.aborts == 0);

    REQUIRE(fake_host::s.reply_count == 1);
    CHECK(fake_host::reply(0).conn == 2);
    CHECK(std::strcmp(status_of(0), "201 Created") == 0);
    CHECK(std::strcmp(fake_host::reply(0).body, "stored apps/hello.bin (12 bytes)\n") == 0);
    CHECK(std::strstr(fake_host::last_log(), "PUT /fs/apps/hello.bin -> 201 Created") != nullptr);
}

TEST_CASE("a PUT to /flash/ lands on the flash volume")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("nor-bytes!!"), 11);
    AppletRequest r = request("PUT", "/flash/apps/blink.app", kToken, 11);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.write_vol == static_cast<int>(APPLET_VOL_FLASH));
    CHECK(std::strcmp(fake_host::s.write_name, "apps/blink.app") == 0);
    CHECK(std::strcmp(status_of(0), "201 Created") == 0);
}

TEST_CASE("a body larger than the transfer buffer is stored whole")
{
    setup();
    static uint8_t big[1200];
    for (size_t i = 0; i < sizeof big; ++i) big[i] = static_cast<uint8_t>(i * 7);
    fake_host::set_body(big, sizeof big);
    AppletRequest r = request("PUT", "/fs/big.bin", kToken, sizeof big);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.written_len == sizeof big);
    CHECK(std::memcmp(fake_host::s.written, big, sizeof big) == 0);
    CHECK(std::strcmp(status_of(0), "201 Created") == 0);
}

TEST_CASE("a missing or wrong token is refused with 401 before the body is read")
{
    const char* tokens[] = {"", "nope", "s3cre", "s3cretX"};
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello"), 5);
    int conn = 0;
    for (const char* tok : tokens) {
        AppletRequest r = request("PUT", "/fs/a.txt", tok, 5, true, conn++);
        REQUIRE(handle(fake_host::host(), &r) == 1);
    }

    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
    for (int i = 0; i < 4; ++i)
        CHECK(std::strcmp(status_of(i), "401 Unauthorized") == 0);
}

TEST_CASE("with no upload token configured, uploads and formats are off (403)")
{
    setup("");
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello"), 5);
    AppletRequest put = request("PUT", "/fs/a.txt", "", 5);
    AppletRequest fmt = request("POST", "/fs/format?confirm=ERASE", "", 0);

    REQUIRE(handle(fake_host::host(), &put) == 1);
    REQUIRE(handle(fake_host::host(), &fmt) == 1);
    CHECK(std::strcmp(status_of(0), "403 Forbidden") == 0);
    CHECK(std::strcmp(status_of(1), "403 Forbidden") == 0);
    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
    CHECK(fake_host::s.formats == 0);
}

TEST_CASE("unsafe or malformed file names are refused before the body is read")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello"), 5);
    const char* names[] = {
        "/fs/",            // empty
        "/fs/../x",        // parent escape
        "/fs/a/../x",
        "/fs/./x",         // current directory
        "/fs/a//b",        // empty segment
        "/fs/a/",          // trailing slash
        "/fs/a%20b",       // characters outside the allowed set
        "/fs/x?y=1",       // a query string is not part of the name
    };
    int conn = 0;
    for (const char* p : names) {
        AppletRequest r = request("PUT", p, kToken, 5, true, conn++);
        REQUIRE(handle(fake_host::host(), &r) == 1);
    }

    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
    for (int i = 0; i < conn; ++i)
        CHECK(std::strcmp(status_of(i), "400 Bad Request") == 0);
}

TEST_CASE("a PUT needs a Content-Length and a body the transport kept")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello"), 5);
    AppletRequest none = request("PUT", "/fs/a.txt", kToken, 0);
    AppletRequest held = request("PUT", "/fs/a.txt", kToken, 5, false, 1);

    REQUIRE(handle(fake_host::host(), &none) == 1);
    REQUIRE(handle(fake_host::host(), &held) == 1);
    CHECK(std::strcmp(status_of(0), "411 Length Required") == 0);
    CHECK(std::strcmp(status_of(1), "503 Service Unavailable") == 0);
    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
}

TEST_CASE("a body above 1 MiB is refused with 413 without reading it")
{
    setup();
    AppletRequest r = request("PUT", "/fs/big.bin", kToken, 2u * 1024u * 1024u);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(std::strcmp(status_of(0), "413 Payload Too Large") == 0);
    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
}

TEST_CASE("a body that ends early is reported with 408 and the partial file is dropped")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello, card!"), 5);  // 12 announced
    AppletRequest r = request("PUT", "/fs/part.bin", kToken, 12);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(std::strcmp(status_of(0), "408 Request Timeout") == 0);
    CHECK(fake_host::s.commits == 0);
    CHECK(fake_host::s.aborts == 1);
}

TEST_CASE("a failed write answers 500 and aborts the file")
{
    setup();
    fake_host::s.write_ok = false;
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello, card!"), 12);
    AppletRequest r = request("PUT", "/fs/full.bin", kToken, 12);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.commits == 0);
    CHECK(fake_host::s.aborts == 1);
    CHECK(std::strcmp(status_of(0), "500 Internal Server Error") == 0);
}

TEST_CASE("a failed commit answers 500 and aborts the file")
{
    setup();
    fake_host::s.commit_ok = false;
    fake_host::set_body(reinterpret_cast<const uint8_t*>("hello, card!"), 12);
    AppletRequest r = request("PUT", "/fs/full.bin", kToken, 12);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.commits == 1);
    CHECK(fake_host::s.aborts == 1);
    CHECK(std::strcmp(status_of(0), "500 Internal Server Error") == 0);
}

TEST_CASE("a name that does not fit the path buffer is refused, not truncated")
{
    setup();
    fake_host::set_body(reinterpret_cast<const uint8_t*>("abcd"), 4);
    const std::string longpath = "/flash/" + std::string(60, 'a') + ".bin";
    AppletRequest r = request("PUT", longpath.c_str(), kToken, 4);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(std::strcmp(status_of(0), "400 Bad Request") == 0);
    CHECK(fake_host::s.body_reads == 0);
    CHECK(fake_host::s.begins == 0);
}

TEST_CASE("POST format needs the token and the explicit confirmation")
{
    setup();
    AppletRequest noTok = request("POST", "/fs/format?confirm=ERASE", "", 0, true, 0);
    AppletRequest badTok = request("POST", "/fs/format?confirm=ERASE", "nope", 0, true, 1);
    AppletRequest noConf = request("POST", "/fs/format", kToken, 0, true, 2);
    AppletRequest wrongConf = request("POST", "/fs/format?confirm=yes", kToken, 0, true, 3);

    CHECK(handle(fake_host::host(), &noTok) == 1);
    CHECK(handle(fake_host::host(), &badTok) == 1);
    CHECK(handle(fake_host::host(), &noConf) == 1);
    CHECK(handle(fake_host::host(), &wrongConf) == 1);

    CHECK(std::strcmp(status_of(0), "401 Unauthorized") == 0);
    CHECK(std::strcmp(status_of(1), "401 Unauthorized") == 0);
    CHECK(std::strcmp(status_of(2), "400 Bad Request") == 0);
    CHECK(std::strcmp(status_of(3), "400 Bad Request") == 0);
    CHECK(fake_host::s.formats == 0);
}

TEST_CASE("POST /fs/format with the token and ERASE formats the card")
{
    setup();
    AppletRequest r = request("POST", "/fs/format?confirm=ERASE", kToken, 0);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.formats == 1);
    CHECK(fake_host::s.format_vol == static_cast<int>(APPLET_VOL_CARD));
    CHECK(std::strcmp(status_of(0), "200 OK") == 0);
    CHECK(std::strcmp(fake_host::reply(0).body, "formatted, volume is empty\n") == 0);
}

TEST_CASE("POST /flash/format formats the flash volume and nothing else")
{
    setup();
    AppletRequest r = request("POST", "/flash/format?confirm=ERASE", kToken, 0);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(fake_host::s.formats == 1);
    CHECK(fake_host::s.format_vol == static_cast<int>(APPLET_VOL_FLASH));
    CHECK(fake_host::s.begins == 0);
}

TEST_CASE("a failed format answers 500")
{
    setup();
    fake_host::s.format_ok = false;
    AppletRequest r = request("POST", "/flash/format?confirm=ERASE", kToken, 0);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    CHECK(std::strcmp(status_of(0), "500 Internal Server Error") == 0);
}

TEST_CASE("other POST paths are not the store's: it declines them and writes nothing")
{
    setup();
    AppletRequest r = request("POST", "/fs/other?confirm=ERASE", kToken, 0);

    CHECK(handle(fake_host::host(), &r) == 0);
    CHECK(fake_host::s.reply_count == 0);
    CHECK(fake_host::s.formats == 0);
}

} // TEST_SUITE
