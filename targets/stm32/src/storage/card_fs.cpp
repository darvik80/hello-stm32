#include "storage/card_fs.h"

#include <cstring>

#include "board/board.h"
#include "storage/lfs_volume.h"
#include "storage/sd_card.h"

namespace cardfs {
namespace {

constexpr uint32_t kSectorSize    = 512u;
constexpr uint32_t kBlockSize     = 4096u;                    // eight sectors
constexpr uint32_t kSectorsPerBlk = kBlockSize / kSectorSize;
constexpr uint8_t  kSignatureHi   = 0x55u;                    // MBR / FAT boot sector signature
constexpr uint8_t  kSignatureLo   = 0xAAu;

/// The whole card as a LittleFS medium: sector reads and writes, erase by 0xFF over sectors.
class SdMedium final : public BlockMedium {
public:
    bool read(uint32_t addr, uint8_t* out, uint32_t len) override
    {
        uint8_t sector[kSectorSize];
        while (len > 0) {
            const uint32_t off = addr % kSectorSize;
            const uint32_t n   = (kSectorSize - off < len) ? (kSectorSize - off) : len;
            if (!sdcard::read_sector(addr / kSectorSize, sector))
                return false;
            std::memcpy(out, sector + off, n);
            out  += n;
            addr += n;
            len  -= n;
        }
        return true;
    }

    bool program(uint32_t addr, const uint8_t* in, uint32_t len) override
    {
        uint8_t sector[kSectorSize];
        while (len > 0) {
            const uint32_t off = addr % kSectorSize;
            const uint32_t n   = (kSectorSize - off < len) ? (kSectorSize - off) : len;
            const uint32_t lba = addr / kSectorSize;
            if (n != kSectorSize && !sdcard::read_sector(lba, sector))
                return false;
            std::memcpy(sector + off, in, n);
            if (!sdcard::write_sector(lba, sector))
                return false;
            in   += n;
            addr += n;
            len  -= n;
        }
        return true;
    }

    bool erase(uint32_t addr, uint32_t len) override
    {
        uint8_t erased[kSectorSize];
        std::memset(erased, 0xFF, sizeof erased);
        const uint32_t first = addr / kSectorSize;
        const uint32_t count = len / kSectorSize;
        for (uint32_t s = 0; s < count; ++s) {
            if (!sdcard::write_sector(first + s, erased))
                return false;
        }
        return true;
    }
};

/// A card whose sector 0 carries a FAT boot sector or an MBR is someone else's data.
bool looks_foreign(const uint8_t* first_sector)
{
    return first_sector[510] == kSignatureHi && first_sector[511] == kSignatureLo;
}

SdMedium             g_medium;
CCMRAM_BSS LfsVolume g_vol(g_medium);
bool                 g_card_ready = false;   ///< sdcard::init() succeeded; the medium is usable.

} // namespace

Result mount_or_format_blank(sdcard::CardInfo& info)
{
    g_card_ready = false;
    if (!sdcard::init(info))
        return Result::NoCard;
    g_vol.configure(VolumeLayout{kBlockSize, info.sectors / kSectorsPerBlk, kSectorSize, -1});
    g_card_ready = true;

    switch (g_vol.mount_or_format(looks_foreign)) {
    case LfsVolume::Result::Mounted:     return Result::Mounted;
    case LfsVolume::Result::Formatted:   return Result::Formatted;
    case LfsVolume::Result::ForeignData: return Result::ForeignData;
    case LfsVolume::Result::Failed:      break;
    }
    return Result::Failed;
}

bool format()
{
    return g_card_ready && g_vol.format();
}

bool mounted()
{
    return g_vol.mounted();
}

bool usage(uint32_t& used_blocks, uint32_t& total_blocks)
{
    return g_vol.usage(used_blocks, total_blocks);
}

bool write_file(const char* path, const void* data, uint32_t len)
{
    return g_vol.write_file(path, data, len);
}

bool read_file(const char* path, void* buf, uint32_t cap, uint32_t& len)
{
    return g_vol.read_file(path, buf, cap, len);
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

LfsVolume& volume()
{
    return g_vol;
}

} // namespace cardfs
