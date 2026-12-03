/**
 * @file applet_link_test.cpp
 * @brief Host tests for applet linking: block bounds, relocation, export lookup and the
 *        JSON pair reader used by the desired "apps" attribute.
 *
 * The loader runs these functions on the board (applet/applet_link.h).
 */
#include <doctest.h>

#include <cstring>
#include <string>
#include <vector>

#include "applet/applet_link.h"

using namespace applet;

namespace {

constexpr uintptr_t kBlock = 0x20018000u;   ///< Where a test pretends the image lives.

} // namespace

TEST_SUITE("applet_link") {

TEST_CASE("in_block accepts ranges that lie inside the block only")
{
    CHECK(in_block(kBlock, kBlock, 16, 16));
    CHECK(in_block(kBlock + 15, kBlock, 16, 1));
    CHECK_FALSE(in_block(kBlock + 15, kBlock, 16, 2));
    CHECK_FALSE(in_block(kBlock - 4, kBlock, 16, 4));
    CHECK_FALSE(in_block(kBlock + 16, kBlock, 16, 1));
}

TEST_CASE("in_block counts a Thumb function address as the block offset it names")
{
    CHECK(in_block(kBlock + 1, kBlock, 16, 2));          // Thumb entry at offset 0, 2 bytes
    CHECK_FALSE(in_block(kBlock + 0x100 + 1, kBlock, 16, 2));
    CHECK_FALSE(in_block(kBlock + 15, kBlock, 16, 2));   // odd data address, not a function
}

TEST_CASE("in_block does not overflow near the top of the address space")
{
    // 0x10 bytes at 0xFFFFFFF0 fit a 0x10 block there; 0x20 bytes do not.
    CHECK(in_block(0xFFFFFFF0u, 0xFFFFFFF0u, 0x10u, 0x10u));
    CHECK_FALSE(in_block(0xFFFFFFF0u, 0xFFFFFFF0u, 0x10u, 0x20u));
}

TEST_CASE("cstr_in_block requires a NUL inside the block")
{
    const char ok[]  = {'s', 'i', 't', 'e', '\0', 'x'};
    const char bad[] = {'s', 'i', 't', 'e'};
    const uintptr_t base = reinterpret_cast<uintptr_t>(ok);
    CHECK(cstr_in_block(ok, base, sizeof ok));
    CHECK_FALSE(cstr_in_block(bad, reinterpret_cast<uintptr_t>(bad), sizeof bad));
    CHECK_FALSE(cstr_in_block(nullptr, base, sizeof ok));
}

TEST_CASE("apply_reloc adds the block base to the word at the offset")
{
    uint8_t image[16] = {};
    const uint32_t w0 = 0x00000010u, w1 = 0x00000020u;
    std::memcpy(image + 4, &w0, 4);
    std::memcpy(image + 12, &w1, 4);

    REQUIRE(apply_reloc(image, sizeof image, 4, 0x20018000u));
    REQUIRE(apply_reloc(image, sizeof image, 12, 0x20018000u));

    uint32_t a = 0, b = 0;
    std::memcpy(&a, image + 4, 4);
    std::memcpy(&b, image + 12, 4);
    CHECK(a == 0x20018010u);
    CHECK(b == 0x20018020u);
}

TEST_CASE("apply_reloc keeps the Thumb bit of a function address")
{
    uint8_t image[8] = {};
    const uint32_t thumb = 0x0000001Du;           // function at offset 0x1C, Thumb
    std::memcpy(image, &thumb, 4);
    REQUIRE(apply_reloc(image, sizeof image, 0, 0x20018000u));
    uint32_t v = 0;
    std::memcpy(&v, image, 4);
    CHECK(v == 0x2001801Du);
}

TEST_CASE("apply_reloc refuses offsets that are misaligned or outside the image")
{
    uint8_t image[8] = {};
    CHECK_FALSE(apply_reloc(image, sizeof image, 2, 0x20018000u));
    CHECK_FALSE(apply_reloc(image, sizeof image, 8, 0x20018000u));
    CHECK_FALSE(apply_reloc(image, sizeof image, 6, 0x20018000u));   // word would end at 10
    CHECK(apply_reloc(image, sizeof image, 4, 0x20018000u));
}

TEST_CASE("find_export returns the address of the named symbol")
{
    int value = 7;
    const void* func = reinterpret_cast<const void*>(static_cast<uintptr_t>(0x20018001u));
    const AppletExport table[] = {
        {"store_put", func},
        {"store_size", &value},
    };
    CHECK(find_export(table, 2, "store_put") == func);
    CHECK(find_export(table, 2, "store_size") == &value);
    CHECK(find_export(table, 2, "missing") == nullptr);
    CHECK(find_export(table, 1, "store_size") == nullptr);   // beyond the count
    CHECK(find_export(nullptr, 0, "store_put") == nullptr);
}

TEST_CASE("a relocated image reads its own pointers at the block it was placed at")
{
    // An image with one absolute word (offset 4) holding an address inside the image
    // (offset 8), linked for base 0. The loader adds the block base to that word.
    std::vector<uint8_t> image(16, 0);
    const uint32_t link_addr = 8u;
    std::memcpy(image.data() + 4, &link_addr, 4);

    REQUIRE(apply_reloc(image.data(), static_cast<uint32_t>(image.size()), 4,
                        static_cast<uint32_t>(kBlock)));

    uint32_t p = 0;
    std::memcpy(&p, image.data() + 4, 4);
    CHECK(p == kBlock + 8);
    CHECK(in_block(p, kBlock, 16, 4));
}

} // TEST_SUITE
