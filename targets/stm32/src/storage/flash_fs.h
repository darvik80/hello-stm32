#ifndef FLASH_FS_H
#define FLASH_FS_H

#include <cstdint>

#include "storage/lfs_volume.h"

/**
 * @brief LittleFS on the on-board W25Q16 (2 MiB), the second volume next to the microSD.
 *
 * Intended for applets and small configuration; the card holds large files. The
 * volume uses 4 KiB blocks and wear levelling (the chip has a finite erase life).
 *
 * Format policy matches the card: a blank chip (first sector all 0xFF) is formatted
 * on mount; a chip with other data is reported as ForeignData and left alone until
 * format() is called after the user confirmed.
 *
 * Requires w25q16::init() before mount_or_format(). Single owner: one process at a time.
 */
namespace flashfs {

/** @brief Mount the volume, or format a blank chip. The chip must have answered its JEDEC ID. */
LfsVolume::Result mount_or_format();

/** @brief Erase the volume's filesystem and create an empty one. Destroys its files. */
bool format();

/** @brief True after a successful mount. */
bool mounted();

/** @brief Blocks in use and blocks in total. */
bool usage(uint32_t& used_blocks, uint32_t& total_blocks);

/** @brief Streamed write of one file; see LfsVolume::write_begin(). */
bool write_begin(const char* path);
bool write_chunk(const void* data, uint32_t len);
bool write_end();
void write_abort();

/** @brief Read a whole file; see LfsVolume::read_file(). */
bool read_file(const char* path, void* buf, uint32_t cap, uint32_t& len);

/** @brief The volume itself, for the core modules that share it (the applet loader, see applet/applet_host.h). */
LfsVolume& volume();

} // namespace flashfs

#endif // FLASH_FS_H
