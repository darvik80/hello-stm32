#include "storage/flash_fs.h"

#include "board/board.h"
#include "storage/w25q16.h"

namespace flashfs {
namespace {

constexpr uint32_t kIo         = 512u;      ///< Read, program and cache size; NorMedium splits programs at pages.
constexpr uint32_t kBlockSize  = w25q16::kSectorBytes;   // 4 KiB erase unit
constexpr uint32_t kBlockCount = w25q16::kCapacityBytes / kBlockSize;   // 512
constexpr int32_t  kBlockCycles = 500;      ///< Erase cycles per block before the data moves on.

/// The on-board chip as a LittleFS medium. Programs are split at page boundaries.
class NorMedium final : public BlockMedium {
public:
    bool read(uint32_t addr, uint8_t* out, uint32_t len) override
    {
        return w25q16::read_bytes(addr, out, len);
    }

    bool program(uint32_t addr, const uint8_t* in, uint32_t len) override
    {
        while (len > 0) {
            const uint32_t room = w25q16::kPageBytes - (addr % w25q16::kPageBytes);
            const uint32_t n    = (room < len) ? room : len;
            if (!w25q16::page_program(addr, in, n))
                return false;
            in   += n;
            addr += n;
            len  -= n;
        }
        return true;
    }

    bool erase(uint32_t addr, uint32_t len) override
    {
        for (uint32_t off = 0; off < len; off += w25q16::kSectorBytes) {
            if (!w25q16::erase_sector(addr + off))
                return false;
        }
        return true;
    }
};

/// Blank means every byte of the first sector is erased.
bool looks_foreign(const uint8_t* first)
{
    for (uint32_t i = 0; i < kIo; ++i) {
        if (first[i] != 0xFF)
            return true;
    }
    return false;
}

NorMedium            g_medium;
CCMRAM_BSS LfsVolume g_vol(g_medium);
bool                 g_configured = false;

} // namespace

LfsVolume::Result mount_or_format()
{
    if (!g_configured) {
        g_vol.configure(VolumeLayout{kBlockSize, kBlockCount, kIo, kBlockCycles});
        g_configured = true;
    }
    return g_vol.mount_or_format(looks_foreign);
}

bool format()
{
    return g_configured && g_vol.format();
}

bool mounted()
{
    return g_vol.mounted();
}

bool usage(uint32_t& used_blocks, uint32_t& total_blocks)
{
    return g_vol.usage(used_blocks, total_blocks);
}

bool write_begin(const char* path)
{
    return g_vol.write_begin(path);
}

bool write_chunk(const void* data, uint32_t len)
{
    return g_vol.write_chunk(data, len);
}

bool write_end()
{
    return g_vol.write_end();
}

void write_abort()
{
    g_vol.write_abort();
}

bool read_file(const char* path, void* buf, uint32_t cap, uint32_t& len)
{
    return g_vol.read_file(path, buf, cap, len);
}

LfsVolume& volume()
{
    return g_vol;
}

} // namespace flashfs
