//------------------------------------------------------------------------------
/**
 * @file lfs_volume_test.cpp
 * @brief Host tests for LfsVolume on a RAM-backed NOR-like medium (tests/ram_nor.h).
 */
#include <doctest.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "ram_nor.h"
#include "storage/lfs_volume.h"

namespace {

using ram_nor::Rig;
using ram_nor::RamMedium;

/// Foreign-data test: anything with a 0x55 0xAA signature in sector 0 is not ours.
bool has_boot_signature(const uint8_t* first)
{
    return first[510] == 0x55 && first[511] == 0xAA;
}

std::string read_back(LfsVolume& v, const char* path)
{
    std::vector<char> buf(8192, '\0');
    uint32_t len = 0;
    if (!v.read_file(path, buf.data(), static_cast<uint32_t>(buf.size()), len)) return "<missing>";
    return std::string(buf.data(), len);
}

} // namespace

TEST_SUITE("lfs_volume") {

TEST_CASE("a blank medium is formatted and mounted")
{
    Rig r;
    CHECK(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    CHECK(r.volume.mounted());

    uint32_t used = 0, total = 0;
    REQUIRE(r.volume.usage(used, total));
    CHECK(total == ram_nor::kBlockCount);
    CHECK(used < total);
}

TEST_CASE("files survive a remount on the same medium")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    REQUIRE(r.volume.write_file("apps/blink.cfg", "period=500", 10));

    LfsVolume again(*r.medium);
    again.configure(ram_nor::layout());
    CHECK(again.mount_or_format(has_boot_signature) == LfsVolume::Result::Mounted);
    CHECK(read_back(again, "apps/blink.cfg") == "period=500");
}

TEST_CASE("a medium with other data is left untouched")
{
    Rig r;
    // A card-style boot sector: 0x55AA at the end, everything else erased.
    r.medium->program(510, reinterpret_cast<const uint8_t*>("\x55\xAA"), 2);
    const std::vector<uint8_t> before(r.medium->bytes(), r.medium->bytes() + ram_nor::kBlockSize);

    CHECK(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::ForeignData);
    CHECK_FALSE(r.volume.mounted());
    CHECK(std::memcmp(r.medium->bytes(), before.data(), ram_nor::kBlockSize) == 0);
}

TEST_CASE("a streamed write replaces the file only on commit")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    REQUIRE(r.volume.write_file("cfg.txt", "old", 3));

    REQUIRE(r.volume.write_begin("cfg.txt"));
    REQUIRE(r.volume.write_chunk("new-data", 8));
    r.volume.write_abort();
    CHECK(read_back(r.volume, "cfg.txt") == "old");

    REQUIRE(r.volume.write_begin("cfg.txt"));
    REQUIRE(r.volume.write_chunk("new-", 4));
    REQUIRE(r.volume.write_chunk("data", 4));
    REQUIRE(r.volume.write_end());
    CHECK(read_back(r.volume, "cfg.txt") == "new-data");
}

TEST_CASE("a stream larger than one io block arrives intact")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);

    std::string payload;
    for (int i = 0; i < 3000; ++i) payload.push_back(static_cast<char>('a' + i % 26));

    REQUIRE(r.volume.write_begin("apps/big.bin"));
    for (size_t off = 0; off < payload.size(); off += 700) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(700, payload.size() - off));
        REQUIRE(r.volume.write_chunk(payload.data() + off, n));
    }
    REQUIRE(r.volume.write_end());
    CHECK(read_back(r.volume, "apps/big.bin") == payload);
}

TEST_CASE("parent directories are created for a streamed write and for write_file")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);

    REQUIRE(r.volume.write_begin("a/b/c/deep.txt"));
    REQUIRE(r.volume.write_chunk("x", 1));
    REQUIRE(r.volume.write_end());
    CHECK(read_back(r.volume, "a/b/c/deep.txt") == "x");

    REQUIRE(r.volume.write_file("site/sub/one.txt", "y", 1));
    CHECK(read_back(r.volume, "site/sub/one.txt") == "y");
}

TEST_CASE("only one stream may be open at a time")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);

    REQUIRE(r.volume.write_begin("one.txt"));
    CHECK_FALSE(r.volume.write_begin("two.txt"));
    r.volume.write_abort();
    CHECK(r.volume.write_begin("two.txt"));
    r.volume.write_abort();
}

TEST_CASE("format erases every file")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    REQUIRE(r.volume.write_file("keep.txt", "data", 4));

    REQUIRE(r.volume.format());
    CHECK(r.volume.mounted());
    CHECK(read_back(r.volume, "keep.txt") == "<missing>");
}

TEST_CASE("a volume that is not mounted refuses file operations")
{
    Rig r;   // configured, never mounted
    CHECK_FALSE(r.volume.write_file("x.txt", "y", 1));
    CHECK_FALSE(r.volume.write_begin("x.txt"));
    uint32_t size = 0;
    CHECK_FALSE(r.volume.open_read("x.txt", size));
}

TEST_CASE("a ranged reader returns the file in pieces, then the end")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);

    std::string payload;
    for (int i = 0; i < 2000; ++i) payload.push_back(static_cast<char>('A' + i % 23));
    REQUIRE(r.volume.write_file("site/big.bin", payload.data(), static_cast<uint32_t>(payload.size())));

    uint32_t size = 0;
    REQUIRE(r.volume.open_read("site/big.bin", size));
    CHECK(size == payload.size());

    std::string got;
    uint8_t chunk[300];
    for (uint32_t off = 0;;) {
        const int n = r.volume.read_at(off, chunk, sizeof chunk);
        REQUIRE(n >= 0);
        if (n == 0) break;
        got.append(reinterpret_cast<const char*>(chunk), static_cast<size_t>(n));
        off += static_cast<uint32_t>(n);
    }
    CHECK(got == payload);

    // Seeking back works: the reader is not a one-way stream.
    const int again = r.volume.read_at(10, chunk, 5);
    REQUIRE(again == 5);
    CHECK(std::memcmp(chunk, payload.data() + 10, 5) == 0);
    r.volume.close_read();
}

TEST_CASE("only one reader is open at a time, and a missing file is refused")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    REQUIRE(r.volume.write_file("a.txt", "abc", 3));

    uint32_t size = 0;
    CHECK_FALSE(r.volume.open_read("missing.txt", size));
    CHECK(r.volume.read_at(0, nullptr, 0) == -1);   // nothing open: no read

    REQUIRE(r.volume.open_read("a.txt", size));
    CHECK_FALSE(r.volume.open_read("a.txt", size)); // second reader refused
    r.volume.close_read();
    r.volume.close_read();                           // closing twice is harmless
    CHECK(r.volume.read_at(0, nullptr, 0) == -1);
    REQUIRE(r.volume.open_read("a.txt", size));
    CHECK(size == 3);
    r.volume.close_read();
}

TEST_CASE("a reader does not survive a format")
{
    Rig r;
    REQUIRE(r.volume.mount_or_format(has_boot_signature) == LfsVolume::Result::Formatted);
    REQUIRE(r.volume.write_file("a.txt", "abc", 3));

    uint32_t size = 0;
    REQUIRE(r.volume.open_read("a.txt", size));
    REQUIRE(r.volume.format());
    CHECK(r.volume.read_at(0, nullptr, 0) == -1);
    uint32_t size2 = 0;
    CHECK_FALSE(r.volume.open_read("a.txt", size2));
}

} // TEST_SUITE
