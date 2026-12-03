/**
 * @file applet_format_test.cpp
 * @brief Host tests for the applet image format: CRC-32 and header checks.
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

constexpr uint32_t kSlotBase = 0x20018000u;
constexpr uint32_t kSlotSize = 16u * 1024u;

/// A header that passes every check for slot "site".
AppletHeader good_header()
{
    AppletHeader h{};
    h.magic       = APPLET_MAGIC;
    h.abi         = APPLET_ABI;
    h.header_size = sizeof(AppletHeader);
    h.load_addr   = kSlotBase;
    h.image_size  = 256;
    h.mem_size    = 512;
    h.image_crc32 = 0;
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

TEST_CASE("a well-formed header for its slot passes")
{
    const AppletHeader h = good_header();
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::Ok);
}

TEST_CASE("a header with the wrong magic is not an applet")
{
    AppletHeader h = good_header();
    h.magic = 0x12345678u;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadMagic);
}

TEST_CASE("an image built for another ABI is refused")
{
    AppletHeader h = good_header();
    h.abi = APPLET_ABI + 1;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadAbi);
}

TEST_CASE("a header of another size is refused")
{
    AppletHeader h = good_header();
    h.header_size = 40;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadHeaderSize);
}

TEST_CASE("an image linked for another slot is refused")
{
    AppletHeader h = good_header();
    h.load_addr = 0x2001C000u;             // linked for "store"
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadLoadAddr);
}

TEST_CASE("the name must match the slot it is loaded into")
{
    AppletHeader h = good_header();
    std::strcpy(h.name, "store");
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadName);
}

TEST_CASE("a name without a terminating NUL inside its field is refused")
{
    AppletHeader h = good_header();
    std::memset(h.name, 'x', sizeof h.name);
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadName);
}

TEST_CASE("an image too small to hold the entry table is refused")
{
    AppletHeader h = good_header();
    h.image_size = 8;
    h.mem_size   = 8;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadSize);
}

TEST_CASE("a bss end before the image end is an inconsistent size")
{
    AppletHeader h = good_header();
    h.mem_size = 128;
    h.image_size = 256;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::BadSize);
}

TEST_CASE("an image whose memory does not fit the slot is refused")
{
    AppletHeader h = good_header();
    h.mem_size = kSlotSize + 4;
    CHECK(check_header(h, kSlotBase, kSlotSize, "site") == Check::TooLarge);
}

TEST_CASE("the CRC check compares the stored and computed values")
{
    AppletHeader h = good_header();
    h.image_crc32 = 0xCBF43926u;
    CHECK(check_crc(h, 0xCBF43926u) == Check::Ok);
    CHECK(check_crc(h, 0xCBF43927u) == Check::BadCrc);
}

TEST_CASE("every refusal has a readable reason")
{
    CHECK(std::strcmp(check_text(Check::Ok), "ok") == 0);
    CHECK(std::strcmp(check_text(Check::BadCrc), "CRC mismatch") == 0);
    CHECK(std::strcmp(check_text(Check::TooLarge), "image does not fit the slot") == 0);
}

} // TEST_SUITE
