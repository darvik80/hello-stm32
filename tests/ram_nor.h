#ifndef TESTS_RAM_NOR_H
#define TESTS_RAM_NOR_H

#include <cstdint>
#include <cstring>
#include <memory>

#include "storage/lfs_volume.h"

/**
 * @brief RAM stand-in for the W25Q16 under a LittleFS volume, for host tests.
 *
 * Follows NOR rules: erase sets a block to 0xFF and program can only clear bits, so a
 * program over unerased bytes corrupts data the way real flash does. A missing erase
 * shows up in the host tests rather than on the board.
 */
namespace ram_nor {

constexpr uint32_t kBlockSize  = 4096;
constexpr uint32_t kBlockCount = 64;      ///< 256 KiB, enough for LittleFS' wear levelling.
constexpr uint32_t kIoSize     = 512;
constexpr uint32_t kBytes      = kBlockSize * kBlockCount;

class RamMedium final : public BlockMedium {
public:
    RamMedium() { std::memset(mem_, 0xFF, sizeof mem_); }

    bool read(uint32_t addr, uint8_t* buf, uint32_t len) override
    {
        if (addr + len > kBytes) return false;
        std::memcpy(buf, mem_ + addr, len);
        return true;
    }

    bool program(uint32_t addr, const uint8_t* buf, uint32_t len) override
    {
        if (addr + len > kBytes) return false;
        for (uint32_t i = 0; i < len; ++i)
            mem_[addr + i] &= buf[i];     // NOR: programming can only clear bits
        return true;
    }

    bool erase(uint32_t addr, uint32_t len) override
    {
        if (addr + len > kBytes || addr % kBlockSize != 0 || len % kBlockSize != 0) return false;
        std::memset(mem_ + addr, 0xFF, len);
        return true;
    }

    uint8_t* bytes() { return mem_; }

private:
    uint8_t mem_[kBytes];
};

inline VolumeLayout layout()
{
    return VolumeLayout{kBlockSize, kBlockCount, kIoSize, -1};
}

/// Medium plus a configured volume, on the heap because the RAM image is large.
struct Rig {
    std::unique_ptr<RamMedium> medium = std::make_unique<RamMedium>();
    LfsVolume volume{*medium};

    Rig() { volume.configure(layout()); }
};

} // namespace ram_nor

#endif // TESTS_RAM_NOR_H
