/**
 * @file applet_arena_test.cpp
 * @brief Host tests for the applet RAM allocator (applet/applet_arena.h).
 *
 * The region is a made-up address range: the arena only does arithmetic, so the
 * blocks it hands out are checked for placement, alignment and reuse.
 */
#include <doctest.h>

#include "applet/applet_arena.h"

using applet::Arena;

namespace {

constexpr uintptr_t kBase = 0x20018000u;   ///< The real applet RAM start, for flavour.

} // namespace

TEST_SUITE("applet_arena") {

TEST_CASE("the first block starts at the region base")
{
    Arena a;
    a.init(kBase, 1024);
    CHECK(a.alloc(100) == kBase);
    CHECK(a.blocks() == 1);
}

TEST_CASE("blocks are rounded up to 8 bytes and placed one after another")
{
    Arena a;
    a.init(kBase, 1024);
    const uintptr_t x = a.alloc(10);        // takes 16
    const uintptr_t y = a.alloc(8);
    CHECK(x == kBase);
    CHECK(y == kBase + 16);
    CHECK(a.used() == 24);
}

TEST_CASE("a request that does not fit returns 0 and changes nothing")
{
    Arena a;
    a.init(kBase, 64);
    CHECK(a.alloc(65) == 0);
    CHECK(a.alloc(0) == 0);
    CHECK(a.blocks() == 0);
    CHECK(a.alloc(64) == kBase);
    CHECK(a.alloc(8) == 0);
}

TEST_CASE("released space is reused by the next block that fits")
{
    Arena a;
    a.init(kBase, 256);
    const uintptr_t x = a.alloc(64);
    const uintptr_t y = a.alloc(64);
    const uintptr_t z = a.alloc(64);
    REQUIRE(x != 0);
    REQUIRE(y != 0);
    REQUIRE(z != 0);
    a.release(y);                            // a hole in the middle
    CHECK(a.alloc(48) == y);                 // first fit: the hole, not the tail
    CHECK(a.blocks() == 3);
}

TEST_CASE("a hole too small for the request is skipped")
{
    Arena a;
    a.init(kBase, 256);
    const uintptr_t x = a.alloc(32);
    const uintptr_t y = a.alloc(32);
    a.alloc(32);
    a.release(x);                            // 32-byte hole at the start
    CHECK(a.alloc(40) == kBase + 96);        // the tail, after the third block
    (void)y;
}

TEST_CASE("releasing everything gives back the whole region")
{
    Arena a;
    a.init(kBase, 256);
    const uintptr_t x = a.alloc(100);
    const uintptr_t y = a.alloc(100);
    a.release(y);
    a.release(x);
    CHECK(a.blocks() == 0);
    CHECK(a.used() == 0);
    CHECK(a.alloc(256) == kBase);
}

TEST_CASE("releasing an unknown address or 0 changes nothing")
{
    Arena a;
    a.init(kBase, 256);
    const uintptr_t x = a.alloc(32);
    a.release(0);
    a.release(kBase + 8);                    // inside a block, not its start
    a.release(kBase - 8);
    CHECK(a.blocks() == 1);
    CHECK(x == kBase);
}

TEST_CASE("at most kMaxBlocks blocks at once")
{
    Arena a;
    a.init(kBase, 1024);
    for (uint8_t i = 0; i < Arena::kMaxBlocks; ++i) REQUIRE(a.alloc(8) != 0);
    CHECK(a.alloc(8) == 0);
    a.release(kBase);
    CHECK(a.alloc(8) != 0);
}

TEST_CASE("a block at the top of the region is placed exactly at its end")
{
    Arena a;
    a.init(kBase, 32u * 1024u);
    CHECK(a.alloc(32u * 1024u - 8u) == kBase);
    CHECK(a.alloc(16) == 0);
    CHECK(a.alloc(8) == kBase + 32u * 1024u - 8u);
}

} // TEST_SUITE
