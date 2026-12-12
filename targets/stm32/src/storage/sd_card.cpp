#include "storage/sd_card.h"

#include <cstdio>

#include "driver/pin.h"
#include "stm32f4xx.h"

namespace sdcard {
namespace {

constexpr Pin     kPinD0{Pin::Port::C, 8};
constexpr Pin     kPinD1{Pin::Port::C, 9};
constexpr Pin     kPinD2{Pin::Port::C, 10};
constexpr Pin     kPinD3{Pin::Port::C, 11};
constexpr Pin     kPinClk{Pin::Port::C, 12};
constexpr Pin     kPinCmd{Pin::Port::D, 2};
constexpr uint8_t kAfSdio = 12;

// SDIO_CK = 48 MHz / (CLKDIV + 2). The SDIO kernel clock is PLL48CK, which the
// board sets with PLLQ = 7 (336 / 7 = 48 MHz).
constexpr uint8_t kClkDivIdent = 118;   // 400 kHz, identification phase

constexpr uint8_t kCmd0  = 0;
constexpr uint8_t kCmd2  = 2;
constexpr uint8_t kCmd3  = 3;
constexpr uint8_t kCmd6  = 6;
constexpr uint8_t kCmd7  = 7;
constexpr uint8_t kCmd8  = 8;
constexpr uint8_t kCmd9  = 9;
constexpr uint8_t kCmd13 = 13;
constexpr uint8_t kCmd16 = 16;
constexpr uint8_t kCmd17 = 17;
constexpr uint8_t kCmd24 = 24;
constexpr uint8_t kCmd55 = 55;
constexpr uint8_t kAcmd41 = 41;

enum class Resp : uint8_t { None, Short, ShortNoCrc, Long };

// Clears every static flag in STA (same mask as the ST HAL's SDIO_FLAG_STATIC).
constexpr uint32_t kStaticFlags = 0x00C007FFu;

constexpr uint32_t kSpinLimit = 400000u;
constexpr uint32_t kLoopsPerMs = 60000u;     // over-estimate: never shorter than 1 ms

const char* g_err = "";
char        g_detail[96] = {};   ///< formatted error text for the data path
CardType    g_type = CardType::Unknown;
uint16_t    g_rca  = 0;

void spin_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms * kLoopsPerMs; ++i)
        __NOP();
}

bool fail(const char* step)
{
    g_err = step;
    return false;
}

/**
 * @brief Send one command and wait for its response.
 *
 * Returns true when the command completed: no response was expected and it was
 * sent, or a response arrived with a good CRC. ShortNoCrc (R3, OCR) accepts a CRC
 * error, because the card sends no valid CRC for OCR. Response words are read
 * from RESP1..RESP4 by the caller.
 */
bool send_cmd(uint8_t index, uint32_t arg, Resp resp)
{
    SDIO->ICR = kStaticFlags;
    SDIO->ARG = arg;

    uint32_t cmd = (index & 0x3Fu) | SDIO_CMD_CPSMEN;
    if (resp == Resp::Short || resp == Resp::ShortNoCrc)
        cmd |= SDIO_CMD_WAITRESP_0;
    else if (resp == Resp::Long)
        cmd |= SDIO_CMD_WAITRESP_0 | SDIO_CMD_WAITRESP_1;
    SDIO->CMD = cmd;

    for (uint32_t i = 0; i < kSpinLimit; ++i) {
        const uint32_t sta = SDIO->STA;

        if (resp == Resp::None) {
            if (sta & SDIO_STA_CMDSENT) {
                SDIO->ICR = SDIO_STA_CMDSENT;
                return true;
            }
            continue;
        }

        if (sta & SDIO_STA_CTIMEOUT) {
            SDIO->ICR = SDIO_STA_CTIMEOUT;
            return false;
        }
        if (sta & SDIO_STA_CCRCFAIL) {
            SDIO->ICR = SDIO_STA_CCRCFAIL;
            return resp == Resp::ShortNoCrc;
        }
        if (sta & SDIO_STA_CMDREND) {
            SDIO->ICR = SDIO_STA_CMDREND;
            return true;
        }
    }
    return false;
}

/** @brief Decode CID (R2 response) into the public info. */
void decode_cid(CardInfo& info)
{
    const uint32_t w0 = SDIO->RESP1;   // bits 127..96
    const uint32_t w1 = SDIO->RESP2;   // bits 95..64
    const uint32_t w2 = SDIO->RESP3;   // bits 63..32
    const uint32_t w3 = SDIO->RESP4;   // bits 31..0

    info.manufacturer = static_cast<uint8_t>(w0 >> 24);
    info.oem[0] = static_cast<char>((w0 >> 16) & 0xFFu);
    info.oem[1] = static_cast<char>((w0 >> 8) & 0xFFu);
    info.product[0] = static_cast<char>(w0 & 0xFFu);
    info.product[1] = static_cast<char>(w1 >> 24);
    info.product[2] = static_cast<char>((w1 >> 16) & 0xFFu);
    info.product[3] = static_cast<char>((w1 >> 8) & 0xFFu);
    info.product[4] = static_cast<char>(w1 & 0xFFu);
    info.revision = static_cast<uint8_t>(w2 >> 24);
    info.serial = ((w2 & 0xFFFFFFu) << 8) | (w3 >> 24);
    const uint32_t mdt = (w3 >> 8) & 0xFFFu;   // year offset from 2000 in bits 19..12
    info.year = static_cast<uint16_t>(2000u + (mdt >> 4));
    info.month = static_cast<uint8_t>(mdt & 0xFu);
}

/** @brief Decode CSD (R2 response) into the sector count. */
void decode_csd(CardInfo& info)
{
    const uint32_t w0 = SDIO->RESP1;
    const uint32_t w1 = SDIO->RESP2;
    const uint32_t w2 = SDIO->RESP3;

    const uint32_t version = w0 >> 30;
    if (version == 1) {
        // CSD v2 (SDHC/SDXC): C_SIZE in bits 69..48, capacity = (C_SIZE + 1) * 512 KiB.
        const uint32_t c_size = ((w1 & 0x3Fu) << 16) | (w2 >> 16);
        info.sectors = (c_size + 1u) * 1024u;
        return;
    }
    // CSD v1: C_SIZE bits 73..62, C_SIZE_MULT bits 49..47, READ_BL_LEN bits 83..80.
    const uint32_t read_bl_len = (w1 >> 16) & 0xFu;
    const uint32_t c_size = ((w1 & 0x3FFu) << 2) | (w2 >> 30);
    const uint32_t c_size_mult = (w2 >> 15) & 0x7u;
    // bytes = (C_SIZE + 1) * 2^(C_SIZE_MULT + 2) * 2^READ_BL_LEN; sectors = bytes / 512.
    info.sectors = (c_size + 1u) << (c_size_mult + 2u + read_bl_len - 9u);
}

/** @brief Name the first data-path error flag in @p sta, or "none". */
const char* data_error_name(uint32_t sta)
{
    if (sta & SDIO_STA_DTIMEOUT) return "data timeout";
    if (sta & SDIO_STA_DCRCFAIL) return "data CRC error";
    if (sta & SDIO_STA_RXOVERR)  return "FIFO overrun";
    return "no error flag";
}

/** @brief Read one 512-byte block at @p addr (already in card addressing). */
bool read_block(uint32_t addr, uint8_t* buf)
{
    SDIO->ICR = kStaticFlags;
    SDIO->DTIMER = 0x00FFFFFFu;
    SDIO->DLEN = 512u;
    // 512-byte blocks (DBLOCKSIZE = 9), card to controller, data path on.
    SDIO->DCTRL = SDIO_DCTRL_DBLOCKSIZE_0 | SDIO_DCTRL_DBLOCKSIZE_3
                | SDIO_DCTRL_DTDIR | SDIO_DCTRL_DTEN;

    if (!send_cmd(kCmd17, addr, Resp::Short)) {
        SDIO->DCTRL = 0;
        return fail("CMD17 (read block): no response or CRC error");
    }
    // R1 status: any error bit set (31..19) means the card refused the read.
    const uint32_t r1 = SDIO->RESP1;
    if (r1 & 0xFFF80000u) {
        SDIO->DCTRL = 0;
        std::snprintf(g_detail, sizeof g_detail, "CMD17 card status 0x%08lX",
                      static_cast<unsigned long>(r1));
        return fail(g_detail);
    }

    constexpr uint32_t kWords = 512u / 4u;
    uint32_t got = 0;
    uint32_t err_sta = 0;
    for (uint32_t i = 0; i < kSpinLimit && got < kWords; ++i) {
        const uint32_t sta = SDIO->STA;
        if (sta & SDIO_STA_RXDAVL) {
            const uint32_t word = SDIO->FIFO;   // little-endian: first byte in bits 7..0
            buf[got * 4 + 0] = static_cast<uint8_t>(word);
            buf[got * 4 + 1] = static_cast<uint8_t>(word >> 8);
            buf[got * 4 + 2] = static_cast<uint8_t>(word >> 16);
            buf[got * 4 + 3] = static_cast<uint8_t>(word >> 24);
            ++got;
            continue;
        }
        if (sta & (SDIO_STA_DTIMEOUT | SDIO_STA_DCRCFAIL | SDIO_STA_RXOVERR)) {
            err_sta = sta;
            break;
        }
    }

    // Let the controller finish (DBCKEND or DATAEND), then release the data path.
    uint32_t tail = 0;
    for (uint32_t i = 0; i < kSpinLimit; ++i) {
        tail = SDIO->STA;
        if (tail & (SDIO_STA_DBCKEND | SDIO_STA_DATAEND | SDIO_STA_DTIMEOUT | SDIO_STA_DCRCFAIL))
            break;
    }
    if (!err_sta)
        err_sta = tail;
    SDIO->DCTRL = 0;
    SDIO->ICR = kStaticFlags;

    if (got == kWords && !(err_sta & (SDIO_STA_DTIMEOUT | SDIO_STA_DCRCFAIL | SDIO_STA_RXOVERR)))
        return true;

    std::snprintf(g_detail, sizeof g_detail, "data phase: %s, %lu of 128 words, STA=0x%08lX",
                  data_error_name(err_sta), static_cast<unsigned long>(got),
                  static_cast<unsigned long>(err_sta));
    return fail(g_detail);
}

/**
 * @brief Wait until the card leaves the programming state after a write.
 *
 * READY_FOR_DATA (status bit 8) and CURRENT_STATE = tran (4) mean the card can
 * take the next command. Polled with CMD13, one millisecond apart.
 */
bool wait_card_ready()
{
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (!send_cmd(kCmd13, static_cast<uint32_t>(g_rca) << 16, Resp::Short))
            return fail("CMD13 (busy check)");
        const uint32_t status = SDIO->RESP1;
        if ((status & (1u << 8)) && ((status >> 9) & 0xFu) == 4u)
            return true;
        spin_ms(1);
    }
    return fail("card stayed busy after write");
}

/** @brief Write one 512-byte block at @p addr (already in card addressing). */
bool write_block(uint32_t addr, const uint8_t* buf)
{
    SDIO->ICR = kStaticFlags;

    // CMD24 goes first: the data path starts only after the card accepted the block.
    if (!send_cmd(kCmd24, addr, Resp::Short))
        return fail("CMD24 (write block): no response or CRC error");
    const uint32_t r1 = SDIO->RESP1;
    if (r1 & 0xFFF80000u) {
        std::snprintf(g_detail, sizeof g_detail, "CMD24 card status 0x%08lX",
                      static_cast<unsigned long>(r1));
        return fail(g_detail);
    }

    SDIO->DTIMER = 0x00FFFFFFu;
    SDIO->DLEN = 512u;
    // 512-byte blocks (DBLOCKSIZE = 9), controller to card, data path on.
    SDIO->DCTRL = SDIO_DCTRL_DBLOCKSIZE_0 | SDIO_DCTRL_DBLOCKSIZE_3 | SDIO_DCTRL_DTEN;

    constexpr uint32_t kWords = 512u / 4u;
    uint32_t put = 0;
    uint32_t err_sta = 0;
    for (uint32_t i = 0; i < kSpinLimit && put < kWords; ++i) {
        const uint32_t sta = SDIO->STA;
        if (sta & (SDIO_STA_DTIMEOUT | SDIO_STA_DCRCFAIL | SDIO_STA_TXUNDERR)) {
            err_sta = sta;
            break;
        }
        // TXFIFOHE: at least 8 words fit, so eight writes can go without checking again.
        if (sta & SDIO_STA_TXFIFOHE) {
            for (uint32_t k = 0; k < 8u && put < kWords; ++k, ++put) {
                const uint8_t* p = buf + put * 4u;
                SDIO->FIFO = static_cast<uint32_t>(p[0])
                           | (static_cast<uint32_t>(p[1]) << 8)
                           | (static_cast<uint32_t>(p[2]) << 16)
                           | (static_cast<uint32_t>(p[3]) << 24);
            }
        }
    }

    // Wait for the controller to finish the block (DBCKEND or DATAEND), then release the data path.
    uint32_t tail = 0;
    for (uint32_t i = 0; i < kSpinLimit; ++i) {
        tail = SDIO->STA;
        if (tail & (SDIO_STA_DBCKEND | SDIO_STA_DATAEND | SDIO_STA_DTIMEOUT
                    | SDIO_STA_DCRCFAIL | SDIO_STA_TXUNDERR))
            break;
    }
    if (!err_sta)
        err_sta = tail;
    SDIO->DCTRL = 0;
    SDIO->ICR = kStaticFlags;

    const uint32_t kErrors = SDIO_STA_DTIMEOUT | SDIO_STA_DCRCFAIL | SDIO_STA_TXUNDERR;
    if (put != kWords || (err_sta & kErrors)) {
        std::snprintf(g_detail, sizeof g_detail, "write data: %s, %lu of 128 words, STA=0x%08lX",
                      (err_sta & SDIO_STA_TXUNDERR) ? "FIFO underrun" : data_error_name(err_sta),
                      static_cast<unsigned long>(put), static_cast<unsigned long>(err_sta));
        return fail(g_detail);
    }
    return wait_card_ready();
}

} // namespace

const char* last_error()
{
    return g_err;
}

bool card_status(uint32_t& status)
{
    if (g_rca == 0)
        return false;
    if (!send_cmd(kCmd13, static_cast<uint32_t>(g_rca) << 16, Resp::Short))
        return false;
    status = SDIO->RESP1;
    return true;
}

bool set_bus_width(bool four_bit)
{
    if (g_rca == 0)
        return fail("bus width before init");
    if (!send_cmd(kCmd55, static_cast<uint32_t>(g_rca) << 16, Resp::Short))
        return fail("CMD55 (before ACMD6)");
    if (!send_cmd(kCmd6, four_bit ? 0x2u : 0x0u, Resp::Short))
        return fail("ACMD6 (bus width)");
    const uint32_t r1 = SDIO->RESP1;
    if (r1 & 0xFFF80000u) {
        std::snprintf(g_detail, sizeof g_detail, "ACMD6 card status 0x%08lX",
                      static_cast<unsigned long>(r1));
        return fail(g_detail);
    }
    const uint32_t width = four_bit ? SDIO_CLKCR_WIDBUS_0 : 0u;
    SDIO->CLKCR = (SDIO->CLKCR & ~static_cast<uint32_t>(SDIO_CLKCR_WIDBUS)) | width;
    return true;
}

bool set_bus_clock_mhz(uint8_t mhz)
{
    // SDIO_CK = 48 MHz / (CLKDIV + 2). Only exact divisors of 48 are offered.
    if (mhz != 12 && mhz != 8 && mhz != 6 && mhz != 4)
        return false;
    const uint32_t div = 48u / mhz - 2u;
    SDIO->CLKCR = (SDIO->CLKCR & ~static_cast<uint32_t>(SDIO_CLKCR_CLKDIV)) | div;
    return true;
}

bool init(CardInfo& info)
{
    info = CardInfo{};
    g_err = "";
    g_type = CardType::Unknown;
    g_rca = 0;

    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOCEN | RCC_AHB1ENR_GPIODEN;
    RCC->APB2ENR |= RCC_APB2ENR_SDIOEN;

    kPinD0.configure_af(kAfSdio, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kPinD1.configure_af(kAfSdio, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kPinD2.configure_af(kAfSdio, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kPinD3.configure_af(kAfSdio, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kPinCmd.configure_af(kAfSdio, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kPinClk.configure_af(kAfSdio, Pin::Speed::VeryHigh);

    // Power on, identification clock, 1-bit bus.
    SDIO->POWER = SDIO_POWER_PWRCTRL;
    SDIO->CLKCR = SDIO_CLKCR_CLKEN | kClkDivIdent;
    spin_ms(2);

    if (!send_cmd(kCmd0, 0, Resp::None))
        return fail("CMD0");

    // CMD8 echoes the check pattern only on SD 2.0+ cards. A timeout means SD 1.x.
    bool v2 = false;
    if (send_cmd(kCmd8, 0x1AAu, Resp::Short) && (SDIO->RESP1 & 0xFFu) == 0xAAu)
        v2 = true;

    // ACMD41 until the card reports ready (OCR bit 31). Bit 30 tells SDHC from SDSC.
    const uint32_t hcs = v2 ? 0x40000000u : 0u;
    uint32_t ocr = 0;
    bool ready = false;
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (!send_cmd(kCmd55, 0, Resp::Short))
            return fail("CMD55 (no card, or card not responding)");
        if (!send_cmd(kAcmd41, hcs | 0x00FF8000u, Resp::ShortNoCrc))
            return fail("ACMD41");
        ocr = SDIO->RESP1;
        if (ocr & 0x80000000u) {
            ready = true;
            break;
        }
        spin_ms(1);
    }
    if (!ready)
        return fail("ACMD41 (card stayed busy)");

    if (ocr & 0x40000000u)
        g_type = CardType::SdHc;
    else
        g_type = v2 ? CardType::SdV2 : CardType::SdV1;
    info.type = g_type;

    if (!send_cmd(kCmd2, 0, Resp::Long))
        return fail("CMD2 (CID)");
    decode_cid(info);

    if (!send_cmd(kCmd3, 0, Resp::Short))
        return fail("CMD3 (RCA)");
    g_rca = static_cast<uint16_t>(SDIO->RESP1 >> 16);

    if (!send_cmd(kCmd9, static_cast<uint32_t>(g_rca) << 16, Resp::Long))
        return fail("CMD9 (CSD)");
    decode_csd(info);

    if (!send_cmd(kCmd7, static_cast<uint32_t>(g_rca) << 16, Resp::Short))
        return fail("CMD7 (select)");
    spin_ms(2);   // R1b: the card holds DAT0 low while it prepares

    // Switch the data bus to 4 bits, then raise the clock from identification speed.
    if (!set_bus_width(true))
        return false;
    set_bus_clock_mhz(12);

    // SDSC cards use byte addresses and need the block length set. SDHC is fixed at 512.
    if (g_type != CardType::SdHc && !send_cmd(kCmd16, 512u, Resp::Short))
        return fail("CMD16 (block length)");

    return true;
}

bool read_sector(uint32_t lba, uint8_t* buf)
{
    if (g_type == CardType::Unknown)
        return fail("read before init");
    const uint32_t addr = (g_type == CardType::SdHc) ? lba : lba * 512u;
    if (!read_block(addr, buf))
        return false;
    g_err = "";
    return true;
}

bool write_sector(uint32_t lba, const uint8_t* buf)
{
    if (g_type == CardType::Unknown)
        return fail("write before init");
    const uint32_t addr = (g_type == CardType::SdHc) ? lba : lba * 512u;
    if (!write_block(addr, buf))
        return false;
    g_err = "";
    return true;
}

} // namespace sdcard
