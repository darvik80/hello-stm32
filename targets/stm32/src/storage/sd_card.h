#ifndef SD_CARD_H
#define SD_CARD_H

#include <cstdint>

/**
 * @brief microSD card on the board's SDIO slot (U5, MiniSD), 4-bit bus.
 *
 * Wiring, from the board schematic: D0 PC8, D1 PC9, D2 PC10, D3 PC11,
 * CLK PC12, CMD PD2, all AF12. The slot has no card-detect line: presence is
 * found by the card's response to the first commands.
 *
 * Polling only: no DMA, no interrupts. Sectors are 512 bytes.
 */
namespace sdcard {

/** @brief Card generation as reported by CMD8 and the OCR. */
enum class CardType : uint8_t {
    Unknown,
    SdV1,   ///< SD 1.x, byte addressing
    SdV2,   ///< SD 2.0+, standard capacity, byte addressing
    SdHc,   ///< SDHC/SDXC, block addressing
};

/** @brief What the card reports about itself (CID and CSD). */
struct CardInfo {
    CardType type = CardType::Unknown;
    uint32_t sectors = 0;       ///< capacity in 512-byte sectors
    uint8_t  manufacturer = 0;  ///< CID MID
    char     oem[3] = {};       ///< CID OID, two characters
    char     product[6] = {};   ///< CID PNM, five characters
    uint8_t  revision = 0;      ///< CID PRV, BCD (0x10 = 1.0)
    uint32_t serial = 0;        ///< CID PSN
    uint16_t year = 0;          ///< manufacturing date, year
    uint8_t  month = 0;         ///< manufacturing date, month
};

/**
 * @brief Identify the card, select it and switch to a 4-bit bus at 12 MHz.
 * @param[out] info  Filled with CID and CSD data when the call succeeds.
 * @return false if any step failed; last_error() names the step.
 */
bool init(CardInfo& info);

/**
 * @brief Read one 512-byte sector.
 * @param[in]  lba  Logical block (sector) number.
 * @param[out] buf  512 bytes; any alignment.
 * @return false on a command or data error; last_error() names the step.
 */
bool read_sector(uint32_t lba, uint8_t* buf);

/**
 * @brief Write one 512-byte sector and wait until the card is ready again.
 * @param[in] lba  Logical block (sector) number.
 * @param[in] buf  512 bytes; any alignment.
 * @return false on a command, data or busy-timeout error; last_error() names the step.
 */
bool write_sector(uint32_t lba, const uint8_t* buf);

/** @brief Name of the last failed step, or an empty string after success. */
const char* last_error();

/**
 * @brief Change the SDIO clock after init(). Allowed: 12, 8, 6, 4 MHz.
 * @return false for any other value.
 */
bool set_bus_clock_mhz(uint8_t mhz);

/**
 * @brief Switch the card and the controller between 4-bit and 1-bit data (ACMD6).
 * @return false if the card refused the change; last_error() names the step.
 */
bool set_bus_width(bool four_bit);

/**
 * @brief Read the card status register (CMD13).
 * @param[out] status  R1 status; CURRENT_STATE is bits 12..9 (4 = transfer).
 * @return false if the command got no response.
 */
bool card_status(uint32_t& status);

} // namespace sdcard

#endif
