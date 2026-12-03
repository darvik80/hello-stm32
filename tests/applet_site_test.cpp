/**
 * @file applet_site_test.cpp
 * @brief Host tests for the "site" applet: URL -> file on flash, gzip rules, refusals.
 *
 * The applet source is compiled into this test, so its functions are called directly.
 */
#include <doctest.h>

#include <cstring>
#include <string>

#include "applet_fake_host.h"
#include "site/site_applet.cpp"

namespace {

const char kIndexGz[] = "\x1f\x8b\x08 gzip-index-bytes";
const char kCat[]     = "\xff\xd8\xff\xe0 jpeg-bytes";
const char kJson[]    = "\x1f\x8b\x08 gzip-json-bytes";

AppletRequest get(const char* path, int conn = 7)
{
    AppletRequest r{};
    r.conn_id = conn;
    r.method  = "GET";
    r.path    = path;
    return r;
}

} // namespace

TEST_SUITE("applet_site") {

TEST_CASE("the applet describes itself and claims GET paths only")
{
    CHECK(applet_info.abi == APPLET_ABI);
    CHECK(std::strcmp(applet_info.name, "site") == 0);
    CHECK(applet_info.claims == claims);
    CHECK(applet_info.handle == handle);

    AppletRequest r = get("/");
    CHECK(claims(&r));
    r.path = "/cat.jpg";
    CHECK(claims(&r));
    r.path = "relative";                  // not a URL path
    CHECK_FALSE(claims(&r));
    r.path = "/x";
    r.method = "PUT";                     // uploads belong to the store applet
    CHECK_FALSE(claims(&r));
    r.method = "POST";
    CHECK_FALSE(claims(&r));
}

TEST_CASE("GET / serves site/index.html from its gzip copy")
{
    fake_host::reset();
    fake_host::add_file("site/index.html.gz", kIndexGz, sizeof kIndexGz - 1);
    AppletRequest r = get("/", 4);

    REQUIRE(handle(fake_host::host(), &r) == 1);
    REQUIRE(fake_host::s.reply_count == 1);
    const fake_host::Reply& rep = fake_host::reply(0);
    CHECK(rep.conn == 4);
    CHECK(std::strcmp(rep.status, "200 OK") == 0);
    CHECK(std::strcmp(rep.ctype, "text/html; charset=utf-8") == 0);
    CHECK(std::strcmp(rep.enc, "gzip") == 0);
    CHECK(rep.len == sizeof kIndexGz - 1);
    CHECK(rep.body_len == rep.len);
    CHECK(std::memcmp(rep.body, kIndexGz, rep.len) == 0);
    CHECK(rep.streamed);
    CHECK(fake_host::s.file_closes == 1);
    CHECK_FALSE(fake_host::s.file_open_now);
}

TEST_CASE("a file stored under its own name is sent with no encoding")
{
    fake_host::reset();
    fake_host::add_file("site/cat.jpg", kCat, sizeof kCat - 1);
    AppletRequest r = get("/cat.jpg");

    REQUIRE(handle(fake_host::host(), &r) == 1);
    const fake_host::Reply& rep = fake_host::reply(0);
    CHECK(std::strcmp(rep.ctype, "image/jpeg") == 0);
    CHECK(rep.enc[0] == '\0');
    CHECK(rep.len == sizeof kCat - 1);
}

TEST_CASE("a file stored as <name>.gz is sent gzip-encoded under the bare name")
{
    fake_host::reset();
    fake_host::add_file("site/app.js.gz", kJson, sizeof kJson - 1);
    AppletRequest r = get("/app.js");

    REQUIRE(handle(fake_host::host(), &r) == 1);
    const fake_host::Reply& rep = fake_host::reply(0);
    CHECK(std::strcmp(rep.enc, "gzip") == 0);
    CHECK(std::strcmp(rep.ctype, "text/javascript; charset=utf-8") == 0);
    CHECK(fake_host::s.file_opens == 2);          // bare name first, then .gz
}

TEST_CASE("a URL ending in .gz names gzip bytes that are stored under that name")
{
    fake_host::reset();
    fake_host::add_file("site/data.json.gz", kJson, sizeof kJson - 1);
    AppletRequest r = get("/data.json.gz");

    REQUIRE(handle(fake_host::host(), &r) == 1);
    const fake_host::Reply& rep = fake_host::reply(0);
    CHECK(std::strcmp(rep.enc, "gzip") == 0);
    CHECK(std::strcmp(rep.ctype, "application/json") == 0);   // the type of the content
}

TEST_CASE("a missing file is declined and nothing stays open")
{
    fake_host::reset();
    AppletRequest r = get("/nope.html");

    CHECK(handle(fake_host::host(), &r) == 0);
    CHECK(fake_host::s.reply_count == 0);
    CHECK(fake_host::s.file_opens == 2);
    CHECK(fake_host::s.file_closes == 0);
    CHECK_FALSE(fake_host::s.file_open_now);
}

TEST_CASE("names that are not plain file names are declined before storage is read")
{
    fake_host::reset();
    fake_host::add_file("site/a.txt", "x", 1);
    const char* bad[] = {"/../x", "/a//b", "/a/", "/./x", "/a/../b", "//x"};
    for (const char* p : bad) {
        AppletRequest r = get(p);
        CHECK(handle(fake_host::host(), &r) == 0);
    }
    CHECK(fake_host::s.file_opens == 0);
    CHECK(fake_host::s.reply_count == 0);
}

TEST_CASE("a path too long for the file name buffer is declined")
{
    fake_host::reset();
    const std::string url = "/" + std::string(70, 'a') + ".txt";
    AppletRequest r = get(url.c_str());

    CHECK(handle(fake_host::host(), &r) == 0);
    CHECK(fake_host::s.file_opens == 0);
}

TEST_CASE("a body that fails to send is logged and the file is still closed")
{
    fake_host::reset();
    fake_host::add_file("site/cat.jpg", kCat, sizeof kCat - 1);
    fake_host::s.respond_ok = false;
    AppletRequest r = get("/cat.jpg");

    CHECK(handle(fake_host::host(), &r) == 1);     // answered, even though the send failed
    CHECK(fake_host::s.file_closes == 1);
    CHECK(std::strstr(fake_host::last_log(), "send failed: /cat.jpg") != nullptr);
}

TEST_CASE("a file larger than one slice is streamed whole")
{
    fake_host::reset();
    static char big[100];
    for (size_t i = 0; i < sizeof big; ++i)
        big[i] = static_cast<char>('a' + (i % 26));
    fake_host::add_file("site/big.txt", big, sizeof big);
    AppletRequest r = get("/big.txt");

    REQUIRE(handle(fake_host::host(), &r) == 1);
    const fake_host::Reply& rep = fake_host::reply(0);
    CHECK(rep.body_len == sizeof big);
    CHECK(std::memcmp(rep.body, big, 100) == 0);
    CHECK(fake_host::s.file_closes == 1);
}

} // TEST_SUITE
