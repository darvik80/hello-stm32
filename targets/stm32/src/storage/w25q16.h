#ifndef W25Q16_H
#define W25Q16_H

#include <cstdint>

/**
 * @brief Winbond W25Q16 SPI NOR flash (16 Mbit = 2 MiB) on the board, SPI1.
 *
 * Wiring as measured on this board (the chip answers only with CS on PA15; the
 * schematic copy of the DevEBox pinout shows PB0 and does not match the board):
 *   CS PA15 (GPIO), SCK PB3, MISO PB4, MOSI PB5 (all AF5).
 *
 * PA15 is JTDI. Debug must use SWD (the ST-Link default), which leaves it free.
 *
 * Operations are blocking and bounded: a missing chip or a stuck bus returns false
 * instead of hanging. Writes follow NOR rules: a page program can only clear bits,
 * so a range must be erased (sector erase, 4 KiB) before it is programmed again.
 */
namespace w25q16 {

/** @brief JEDEC identification: manufacturer, memory type, capacity code. */
struct JedecId {
    uint8_t manufacturer;
    uint8_t memory_type;
    uint8_t capacity;
};

/** @brief ID returned by a genuine W25Q16: Winbond, SPI NOR, 16 Mbit. */
constexpr JedecId kExpectedId{0xEF, 0x40, 0x15};

constexpr uint32_t kCapacityBytes = 2u * 1024u * 1024u;
constexpr uint32_t kSectorBytes   = 4096u;   ///< Smallest erase unit.
constexpr uint32_t kPageBytes     = 256u;    ///< Program unit; a program wraps at page ends.

/** @brief Configure SPI1 and the CS line. The chip is left deselected. */
void init();

/**
 * @brief Leave deep power-down (0xAB). Harmless if the chip is already awake.
 * @return false if the SPI transfer timed out.
 */
bool release_power_down();

/**
 * @brief Send Read JEDEC ID (0x9F) and read three bytes.
 * @param[out] out  Receives the ID when the call succeeds.
 * @return false if the SPI transfer timed out (no clock, no peripheral).
 */
bool read_jedec_id(JedecId& out);

/**
 * @brief Read Device ID (0x90, three dummy bytes, then manufacturer and device).
 * @param[out] manufacturer  Manufacturer byte (0xEF for Winbond).
 * @param[out] device        Device byte (0x14 for W25Q16).
 */
bool read_device_id(uint8_t& manufacturer, uint8_t& device);

/** @brief Read Status Register 1 (0x05). Reads 0xFF when the chip does not answer. */
bool read_status1(uint8_t& status);

/** @brief Read @p len bytes starting at byte address @p addr (0 .. kCapacityBytes-1). */
bool read_bytes(uint32_t addr, uint8_t* buf, uint32_t len);

/**
 * @brief Program up to one page. The range must not cross a page boundary and must
 *        already be erased (0xFF).
 * @return false on a bus timeout or when the chip stays busy.
 */
bool page_program(uint32_t addr, const uint8_t* buf, uint32_t len);

/** @brief Erase the 4 KiB sector that starts at @p addr (a multiple of kSectorBytes). */
bool erase_sector(uint32_t addr);

} // namespace w25q16

#endif
