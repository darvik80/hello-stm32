#ifndef CARD_FS_H
#define CARD_FS_H

#include <cstdint>

#include "sd_card.h"

class LfsVolume;

/**
 * @brief LittleFS on the whole microSD card, with no partition table.
 *
 * The filesystem starts at sector 0 and owns the card. Blocks are 4 KiB (eight
 * sectors); erasing a block writes 0xFF over its sectors, which LittleFS relies on
 * because it reuses blocks without a separate erase step on SD.
 *
 * Formatting is guarded: mount_or_format_blank() formats only a card whose
 * sector 0 has no 0x55AA signature. A card with a FAT boot sector or MBR is
 * reported as ForeignData and left untouched; format() erases it and must only be
 * called after the user confirmed.
 *
 * Single owner: only one process may call these functions at a time.
 */
namespace cardfs {

/** @brief Outcome of mount_or_format_blank(). */
enum class Result : uint8_t {
    Mounted,      ///< Existing LittleFS mounted.
    Formatted,    ///< Blank card formatted and mounted.
    NoCard,       ///< sdcard::init() failed; see sdcard::last_error().
    ForeignData,  ///< Card holds other data (sector 0 has 0x55AA); not touched.
    Failed,       ///< Mount or format failed.
};

/**
 * @brief Initialise the card and mount LittleFS, formatting a blank card.
 * @param[out] info  Card identity and capacity, filled when the card answered.
 */
Result mount_or_format_blank(sdcard::CardInfo& info);

/**
 * @brief Erase the card and create an empty filesystem. Destroys all data.
 * @return false on failure. Requires a prior mount_or_format_blank() call.
 */
bool format();

/** @brief True after a successful mount. */
bool mounted();

/** @brief Blocks in use and blocks in total on the mounted filesystem. */
bool usage(uint32_t& used_blocks, uint32_t& total_blocks);

/**
 * @brief Create or replace a file with the given bytes.
 * @return false on any filesystem error.
 */
bool write_file(const char* path, const void* data, uint32_t len);

/**
 * @brief Start a streamed write of one file. Creates missing parent directories.
 *
 * Bytes go to "<path>.part" and replace @p path only in write_end(), so a broken
 * upload never damages the previous version. Only one stream may be open at a time.
 * @param path  Relative path, at most 63 characters, e.g. "apps/led.bin".
 * @return false if the filesystem is not mounted, a stream is already open, the
 *         name is too long or the temporary file cannot be created.
 */
bool write_begin(const char* path);

/** @brief Append @p len bytes to the open stream. False on any filesystem error. */
bool write_chunk(const void* data, uint32_t len);

/**
 * @brief Close the stream and move it over the target name.
 * @return false if the file could not be closed or renamed; the temporary file is removed.
 */
bool write_end();

/** @brief Close the stream and remove its temporary file. No-op when no stream is open. */
void write_abort();

/**
 * @brief Read a whole file into @p buf.
 * @param[out] len  Bytes read (may be truncated to @p cap).
 * @return false if the file does not exist or cannot be read.
 */
bool read_file(const char* path, void* buf, uint32_t cap, uint32_t& len);

/** @brief Underlying volume (for KernelFsApi). */
LfsVolume& volume();

} // namespace cardfs

#endif // CARD_FS_H
