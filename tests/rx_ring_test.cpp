//------------------------------------------------------------------------------
/**
 * @file rx_ring_test.cpp
 * @brief Host tests for the SPSC byte ring behind the ESP link.
 */
#include <doctest.h>

#include "utils/rx_ring.h"

TEST_CASE("RxRing starts empty")
{
    RxRing r;
    CHECK(r.empty());
    CHECK(r.used() == 0);

    char c = 'x';
    CHECK_FALSE(r.pop(c));
    CHECK(c == 'x');                      // untouched by a failed pop
}

TEST_CASE("RxRing keeps FIFO order")
{
    RxRing r;
    for (uint8_t i = 0; i < 10; ++i)
        CHECK(r.push(i));
    CHECK(r.used() == 10);
    CHECK_FALSE(r.empty());

    for (uint8_t i = 0; i < 10; ++i) {
        char c = 0;
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == i);
    }
    CHECK(r.empty());
}

TEST_CASE("RxRing capacity is a power of two")
{
    CHECK((RxRing::kCapacity & (RxRing::kCapacity - 1)) == 0);
}

TEST_CASE("RxRing drops the newest byte when full")
{
    RxRing r;
    for (uint16_t i = 0; i < RxRing::kCapacity; ++i)
        REQUIRE(r.push(static_cast<uint8_t>(i)));
    CHECK(r.used() == RxRing::kCapacity);
    CHECK_FALSE(r.push(0xAA));            // full: rejected, nothing overwritten

    char c = 0;
    for (uint16_t i = 0; i < RxRing::kCapacity; ++i) {
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == static_cast<uint8_t>(i));
    }
    CHECK(r.empty());
    CHECK(r.push(0xAA));                  // room again after draining
}

TEST_CASE("RxRing wraps without losing bytes")
{
    RxRing r;
    uint8_t expect = 0;
    for (int round = 0; round < 4 * (int)RxRing::kCapacity; ++round) {
        REQUIRE(r.push(expect));
        char c = 0;
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == expect);
        ++expect;                         // wraps the byte value every 256 rounds
    }
    CHECK(r.empty());
    CHECK(r.used() == 0);
}

TEST_CASE("RxRing stays correct over many partial fill and drain cycles")
{
    // Only the difference head - tail matters, so indices may run far past the
    // buffer size while the producer and consumer stay interleaved.
    RxRing r;
    for (int cycle = 0; cycle < 1000; ++cycle) {
        for (uint16_t i = 0; i < 64; ++i)
            REQUIRE(r.push(static_cast<uint8_t>(i)));
        for (uint16_t i = 0; i < 64; ++i) {
            char c = 0;
            REQUIRE(r.pop(c));
            CHECK(static_cast<uint8_t>(c) == static_cast<uint8_t>(i));
        }
    }
    CHECK(r.empty());
}

TEST_CASE("RxRing reset discards buffered bytes")
{
    RxRing r;
    CHECK(r.push('a'));
    CHECK(r.push('b'));
    r.reset();
    CHECK(r.empty());
    CHECK(r.used() == 0);

    char c = 0;
    CHECK_FALSE(r.pop(c));
    CHECK(r.push('c'));
    REQUIRE(r.pop(c));
    CHECK(c == 'c');
}

TEST_CASE("RxRing stores every byte value")
{
    RxRing r;
    for (int i = 0; i < 256; ++i)
        REQUIRE(r.push(static_cast<uint8_t>(i)));

    for (int i = 0; i < 256; ++i) {
        char c = 0;
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == static_cast<uint8_t>(i));
    }
}
