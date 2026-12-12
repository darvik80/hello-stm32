//------------------------------------------------------------------------------
/**
 * @file dma_rx_ring_test.cpp
 * @brief Host tests for the DMA-fed receive ring: producer index math and
 *        overwrite detection, driven by simulated NDTR values.
 */
#include <doctest.h>

#include "utils/dma_rx_ring.h"

namespace {
constexpr uint16_t kCap = DmaRxRing::kCapacity;

// Tests never run two rings at once, so one storage serves them all.
uint8_t g_ring[kCap];

uint16_t ndtr_at(uint16_t pos)
{
    return static_cast<uint16_t>(kCap - pos);
}
} // namespace

TEST_CASE("DmaRxRing starts empty")
{
    DmaRxRing r(g_ring);
    CHECK(r.empty());
    CHECK(r.used() == 0);
    CHECK(r.dropped() == 0);
    CHECK(r.capacity() == kCap);

    char c = 'x';
    CHECK_FALSE(r.pop(c));
    CHECK(c == 'x');
}

TEST_CASE("DmaRxRing capacity is a power of two")
{
    CHECK((DmaRxRing::kCapacity & (DmaRxRing::kCapacity - 1)) == 0);
}

TEST_CASE("DmaRxRing exposes one contiguous buffer of kCapacity")
{
    DmaRxRing r(g_ring);
    r.buffer()[0] = 'x';
    CHECK(r.buffer()[0] == 'x');    // writable by the DMA controller
    CHECK(ndtr_at(0) == kCap);      // idle stream: nothing written
}

TEST_CASE("DmaRxRing sync with no new bytes keeps it empty")
{
    DmaRxRing r(g_ring);
    r.sync(kCap, false);
    r.sync(kCap, false);
    CHECK(r.empty());
    CHECK(r.used() == 0);
}

TEST_CASE("DmaRxRing delivers bytes in arrival order")
{
    DmaRxRing r(g_ring);
    for (uint16_t i = 0; i < 10; ++i)
        r.buffer()[i] = static_cast<uint8_t>('a' + i);
    r.sync(ndtr_at(10), false);

    CHECK(r.used() == 10);
    for (uint16_t i = 0; i < 10; ++i) {
        char c = 0;
        CHECK(r.pop(c));
        CHECK(c == static_cast<char>('a' + i));
    }
    CHECK(r.empty());
}

TEST_CASE("DmaRxRing advances by the delta between two syncs")
{
    DmaRxRing r(g_ring);
    for (uint16_t i = 0; i < 6; ++i)
        r.buffer()[i] = static_cast<uint8_t>(i);
    r.sync(ndtr_at(6), false);
    CHECK(r.used() == 6);

    for (uint16_t i = 6; i < 15; ++i)
        r.buffer()[i] = static_cast<uint8_t>(i);
    r.sync(ndtr_at(15), false);
    CHECK(r.used() == 15);

    char c = 0;
    for (uint16_t i = 0; i < 15; ++i) {
        CHECK(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == i);
    }

    r.sync(ndtr_at(15), false);     // no new bytes since the last sync
    CHECK(r.empty());
}

TEST_CASE("DmaRxRing handles a wrap with the transfer-complete flag")
{
    DmaRxRing r(g_ring);

    // Fill up to the last 48 bytes of the buffer, then drain that first batch.
    for (uint16_t i = 0; i < kCap - 48; ++i)
        r.buffer()[i] = static_cast<uint8_t>(i);
    r.sync(48, false);
    REQUIRE(r.used() == kCap - 48);
    char c = 0;
    for (uint16_t i = 0; i < kCap - 48; ++i) {
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == static_cast<uint8_t>(i));
    }

    // 100 more bytes cross the boundary: 48 at the end, 52 at the start.
    for (uint16_t i = 0; i < 100; ++i)
        r.buffer()[(kCap - 48 + i) & (kCap - 1)] = static_cast<uint8_t>(i);
    r.sync(ndtr_at(52), true);

    CHECK(r.used() == 100);         // the crossing is already inside the delta
    for (uint16_t i = 0; i < 100; ++i) {
        REQUIRE(r.pop(c));
        CHECK(static_cast<uint8_t>(c) == static_cast<uint8_t>(i));
    }
}

TEST_CASE("DmaRxRing treats a zero delta with a full lap as one buffer")
{
    DmaRxRing r(g_ring);
    r.buffer()[0] = 'Z';
    r.sync(kCap, true);             // NDTR reloaded: exactly one lap arrived
    CHECK(r.used() == kCap);

    char c = 0;
    CHECK(r.pop(c));
    CHECK(c == 'Z');
    CHECK(r.used() == kCap - 1);
}

TEST_CASE("DmaRxRing accepts NDTR zero at the transfer-complete moment")
{
    DmaRxRing r(g_ring);
    r.buffer()[0] = 0x42;
    r.sync(0, true);                // stream reports NDTR = 0 before reload
    CHECK(r.used() == kCap);
    char c = 0;
    CHECK(r.pop(c));
    CHECK(c == 0x42);
}

TEST_CASE("DmaRxRing counts a full lap after a nonzero position")
{
    DmaRxRing r(g_ring);

    // Sit at position 700, drain, then let a whole buffer go by and return to 700.
    for (uint16_t i = 0; i < 700; ++i)
        r.buffer()[i] = 0;
    r.sync(ndtr_at(700), false);
    char c = 0;
    for (uint16_t i = 0; i < 700; ++i)
        REQUIRE(r.pop(c));

    r.sync(ndtr_at(700), true);     // exactly kCapacity bytes since the last sync
    CHECK(r.used() == kCap);
}

TEST_CASE("DmaRxRing detects overwritten bytes and resynchronises")
{
    DmaRxRing r(g_ring);
    for (uint16_t i = 0; i < kCap; ++i)
        r.buffer()[i] = static_cast<uint8_t>(i);
    r.buffer()[500] = 'X';
    r.sync(ndtr_at(0), true);       // one full buffer arrived
    CHECK(r.used() == kCap);

    // 500 bytes beyond the buffer: the oldest 500 are already overwritten.
    r.sync(ndtr_at(500), false);
    CHECK(r.used() == kCap);

    char c = 0;
    CHECK(r.pop(c));
    CHECK(c == 'X');                // buffer[500] after resync
    CHECK(r.dropped() == 500);
    CHECK(r.used() == kCap - 1);
}

TEST_CASE("DmaRxRing reset discards bytes and counters")
{
    DmaRxRing r(g_ring);
    for (uint16_t i = 0; i < 20; ++i)
        r.buffer()[i] = static_cast<uint8_t>(i);
    r.sync(ndtr_at(20), false);
    REQUIRE_FALSE(r.empty());

    r.reset();
    CHECK(r.empty());
    CHECK(r.used() == 0);
    CHECK(r.dropped() == 0);

    char c = 0;
    CHECK_FALSE(r.pop(c));
}
