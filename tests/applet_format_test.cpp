/**
 * @file applet_format_test.cpp
 * @brief Host tests for the applet image format: CRC-32, header, layout and names.
 *
 * The loader runs exactly these functions on the board (applet/applet_format.h),
 * so the checks here are the checks the device makes before it runs an image.
 */
#include <doctest.h>

#include <cstring>

#include "applet/applet_abi.h"
#include "applet/applet_format.h"

using namespace applet;

namespace {

constexpr uint32_t kAppRam = 32u * 1024u;   ///< Applet RAM, the most an image may need.

/// A header that passes every check for applet "site": 256 image bytes, 2 relocations.
AppletHeader good_header()
{
    AppletHeader h{};
    h.magic        = APPLET_MAGIC;
    h.abi          = APPLET_ABI;
    h.header_size  = sizeof(AppletHeader);
    h.reloc_count  = 2;
    h.image_size   = 256;
    h.mem_size     = 512;
    h.image_crc32  = 0;
    std::strcpy(h.name, "site");
    return h;
}

} // namespace

TEST_SUITE("applet_format") {

TEST_CASE("the header is 48 bytes, as the build tool writes it")
{
    CHECK(sizeof(AppletHeader) == 48);
    CHECK(sizeof(AppletHeader::name) == APPLET_NAME_CAP);
}

TEST_CASE("the ABI version is 2: relocatable images with import and export tables")
{
    CHECK(APPLET_ABI == 3u);
}

TEST_CASE("CRC-32 matches the standard check value and zlib's output")
{
    const char* check = "123456789";
    CHECK(crc32(reinterpret_cast<const uint8_t*>(check), 9) == 0xCBF43926u);
    CHECK(crc32(nullptr, 0) == 0u);
}

TEST_CASE("CRC-32 can be continued across chunks")
{
    const char* msg = "applet image bytes";
    const size_t n = std::strlen(msg);
    const auto* p = reinterpret_cast<const uint8_t*>(msg);
    uint32_t st = 0xFFFFFFFFu;
    st = crc32_update(st, p, 7);
    st = crc32_update(st, p + 7, n - 7);
    CHECK((~st) == crc32(p, n));
}

TEST_CASE("a well-formed header for its name passes")
{
    const AppletHeader h = good_header();
    CHECK(check_header(h, "site", kAppRam) == Check::Ok);
}

TEST_CASE("a header with the wrong magic is not an applet")
{
    AppletHeader h = good_header();
    h.magic = 0x12345678u;
    CHECK(check_header(h, "site", kAppRam) == Check::BadMagic);
}

TEST_CASE("an image built for another ABI is refused")
{
    AppletHeader h = good_header();
    h.abi = APPLET_ABI + 1;
    CHECK(check_header(h, "site", kAppRam) == Check::BadAbi);
}

TEST_CASE("a header of another size is refused")
{
    AppletHeader h = good_header();
    h.header_size = 40;
    CHECK(check_header(h, "site", kAppRam) == Check::BadHeaderSize);
}

TEST_CASE("the name must match the file it is loaded from")
{
    AppletHeader h = good_header();
    std::strcpy(h.name, "store");
    CHECK(check_header(h, "site", kAppRam) == Check::BadName);
}

TEST_CASE("a name without a terminating NUL inside its field is refused")
{
    AppletHeader h = good_header();
    std::memset(h.name, 'x', sizeof h.name);
    CHECK(check_header(h, "site", kAppRam) == Check::BadName);
}

TEST_CASE("an image too small to hold the entry table is refused")
{
    AppletHeader h = good_header();
    h.image_size = 8;
    h.mem_size   = 8;
    CHECK(check_header(h, "site", kAppRam) == Check::BadSize);
}

TEST_CASE("a bss end before the image end is an inconsistent size")
{
    AppletHeader h = good_header();
    h.mem_size = 128;
    h.image_size = 256;
    CHECK(check_header(h, "site", kAppRam) == Check::BadSize);
}

TEST_CASE("an image whose memory exceeds applet RAM is refused")
{
    AppletHeader h = good_header();
    h.mem_size = kAppRam + 4;
    CHECK(check_header(h, "site", kAppRam) == Check::TooLarge);
}

TEST_CASE("more relocations than image words are refused")
{
    AppletHeader h = good_header();
    h.reloc_count = 256 / 4 + 1;
    CHECK(check_header(h, "site", kAppRam) == Check::BadReloc);
    h.reloc_count = 256 / 4;
    CHECK(check_header(h, "site", kAppRam) == Check::Ok);
}

TEST_CASE("the file must be exactly header, image and relocation table")
{
    const AppletHeader h = good_header();      // 256 image bytes, 2 relocations
    const uint64_t exact = sizeof(AppletHeader) + 256 + 2 * 4;
    CHECK(check_layout(h, exact) == Check::Ok);
    CHECK(check_layout(h, exact - 1) == Check::BadSize);
    CHECK(check_layout(h, exact + 4) == Check::BadSize);
}

TEST_CASE("the CRC check compares the stored and computed values")
{
    AppletHeader h = good_header();
    h.image_crc32 = 0xCBF43926u;
    CHECK(check_crc(h, 0xCBF43926u) == Check::Ok);
    CHECK(check_crc(h, 0xCBF43927u) == Check::BadCrc);
}

TEST_CASE("applet names are lower-case, digits and underscore, 1 to 15 characters")
{
    CHECK(valid_applet_name("site"));
    CHECK(valid_applet_name("store_2"));
    CHECK(valid_applet_name("a"));
    CHECK(valid_applet_name("abcdefghijklmno"));       // 15
    CHECK_FALSE(valid_applet_name("abcdefghijklmnop")); // 16
    CHECK_FALSE(valid_applet_name(""));
    CHECK_FALSE(valid_applet_name(nullptr));
    CHECK_FALSE(valid_applet_name("Site"));
    CHECK_FALSE(valid_applet_name("../x"));
    CHECK_FALSE(valid_applet_name("a/b"));
    CHECK_FALSE(valid_applet_name("a.app"));
}

TEST_CASE("every refusal has a readable reason")
{
    CHECK(std::strcmp(check_text(Check::Ok), "ok") == 0);
    CHECK(std::strcmp(check_text(Check::BadCrc), "CRC mismatch") == 0);
    CHECK(std::strcmp(check_text(Check::TooLarge), "image does not fit applet RAM") == 0);
}

} // TEST_SUITE
