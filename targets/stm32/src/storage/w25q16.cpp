#include "storage/w25q16.h"

#include <cstring>

#include "driver/pin.h"
#include "stm32f4xx.h"

namespace w25q16 {
namespace {

constexpr Pin   kPinCs{Pin::Port::A, 15};    // CS, plain GPIO output (PA15 on this board)
constexpr Pin   kPinSck{Pin::Port::B, 3};    // SPI1_SCK (remapped), AF5
constexpr Pin   kPinMiso{Pin::Port::B, 4};   // SPI1_MISO (remapped), AF5
constexpr Pin   kPinMosi{Pin::Port::B, 5};   // SPI1_MOSI (remapped), AF5
constexpr uint8_t kAfSpi1 = 5;

constexpr uint8_t kCmdReleasePowerDown = 0xAB;
constexpr uint8_t kCmdReadDeviceId     = 0x90;
constexpr uint8_t kCmdReadJedecId      = 0x9F;
constexpr uint8_t kCmdReadStatus1      = 0x05;
constexpr uint8_t kCmdReadData         = 0x03;
constexpr uint8_t kCmdWriteEnable      = 0x06;
constexpr uint8_t kCmdPageProgram      = 0x02;
constexpr uint8_t kCmdSectorErase4k    = 0x20;

constexpr uint8_t kStatusBusy = 0x01;

// SPI1 sits on APB2 at 84 MHz. BR = 010 selects /8, about 10.5 MHz. The chip is
// rated far higher; the margin covers jumper-wire bring-up.
constexpr uint16_t kBaudDiv8 = SPI_CR1_BR_1;

// Bounded waits: a missing chip or a stuck bus must not hang.
constexpr uint32_t kSpinLimit = 100000u;
// A 4 KiB sector erase takes up to 400 ms; one status poll is a few microseconds.
constexpr uint32_t kIdlePolls = 400000u;

bool wait_for(uint8_t flag)
{
    for (uint32_t i = 0; i < kSpinLimit; ++i) {
        if (SPI1->SR & flag)
            return true;
    }
    return false;
}

bool transfer(uint8_t out, uint8_t& in)
{
    if (!wait_for(SPI_SR_TXE))
        return false;
    SPI1->DR = out;
    if (!wait_for(SPI_SR_RXNE))
        return false;
    in = static_cast<uint8_t>(SPI1->DR);
    return true;
}

/**
 * @brief One chip-select frame: send @p tx bytes, then clock out @p rx_len bytes.
 *
 * Bytes received during the command phase are discarded. Reads return whatever
 * MISO carries while the chip drives it.
 */
bool command(const uint8_t* tx, uint32_t tx_len, uint8_t* rx, uint32_t rx_len)
{
    uint8_t ignored = 0;
    kPinCs.write(false);
    bool ok = true;
    for (uint32_t i = 0; ok && i < tx_len; ++i)
        ok = transfer(tx[i], ignored);
    for (uint32_t i = 0; ok && i < rx_len; ++i)
        ok = transfer(0xFF, rx[i]);
    kPinCs.write(true);
    return ok;
}

bool write_enable()
{
    const uint8_t cmd = kCmdWriteEnable;
    return command(&cmd, 1, nullptr, 0);
}

/// Poll status until the chip finishes its program or erase.
bool wait_idle()
{
    for (uint32_t i = 0; i < kIdlePolls; ++i) {
        uint8_t sr = 0xFF;
        if (!read_status1(sr))
            return false;
        if (!(sr & kStatusBusy))
            return true;
    }
    return false;
}

void address_bytes(uint32_t addr, uint8_t* out)
{
    out[0] = static_cast<uint8_t>(addr >> 16);
    out[1] = static_cast<uint8_t>(addr >> 8);
    out[2] = static_cast<uint8_t>(addr);
}

} // namespace

void init()
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN;
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;

    kPinCs.configure(Pin::Mode::Output, Pin::Speed::High);
    kPinCs.write(true);
    kPinSck.configure_af(kAfSpi1, Pin::Speed::High);
    kPinMosi.configure_af(kAfSpi1, Pin::Speed::High);
    kPinMiso.configure_af(kAfSpi1, Pin::Speed::High, Pin::Pull::Up);   // idle high reads 0xFF

    // Master, mode 0 (CPOL=0, CPHA=0), 8-bit, MSB first. Software NSS: CS is the GPIO above.
    SPI1->CR1 = 0;
    SPI1->CR2 = 0;
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | kBaudDiv8;
    SPI1->CR1 |= SPI_CR1_SPE;
}

bool release_power_down()
{
    const uint8_t cmd = kCmdReleasePowerDown;
    return command(&cmd, 1, nullptr, 0);
}

bool read_jedec_id(JedecId& out)
{
    const uint8_t cmd = kCmdReadJedecId;
    uint8_t id[3] = {0, 0, 0};
    if (!command(&cmd, 1, id, 3))
        return false;
    out = JedecId{id[0], id[1], id[2]};
    return true;
}

bool read_device_id(uint8_t& manufacturer, uint8_t& device)
{
    const uint8_t cmd[4] = {kCmdReadDeviceId, 0x00, 0x00, 0x00};
    uint8_t id[2] = {0, 0};
    if (!command(cmd, 4, id, 2))
        return false;
    manufacturer = id[0];
    device = id[1];
    return true;
}

bool read_status1(uint8_t& status)
{
    const uint8_t cmd = kCmdReadStatus1;
    return command(&cmd, 1, &status, 1);
}

bool read_bytes(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (!buf || addr >= kCapacityBytes || len > kCapacityBytes - addr)
        return false;
    uint8_t cmd[4] = {kCmdReadData, 0, 0, 0};
    address_bytes(addr, cmd + 1);
    return command(cmd, 4, buf, len);
}

bool page_program(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (!buf || len == 0 || len > kPageBytes || addr >= kCapacityBytes)
        return false;
    if ((addr % kPageBytes) + len > kPageBytes)     // would wrap inside the page
        return false;

    uint8_t frame[4 + kPageBytes];
    frame[0] = kCmdPageProgram;
    address_bytes(addr, frame + 1);
    std::memcpy(frame + 4, buf, len);

    if (!write_enable())
        return false;
    if (!command(frame, 4 + len, nullptr, 0))
        return false;
    return wait_idle();
}

bool erase_sector(uint32_t addr)
{
    if (addr % kSectorBytes != 0 || addr >= kCapacityBytes)
        return false;
    uint8_t cmd[4] = {kCmdSectorErase4k, 0, 0, 0};
    address_bytes(addr, cmd + 1);
    if (!write_enable())
        return false;
    if (!command(cmd, 4, nullptr, 0))
        return false;
    return wait_idle();
}

} // namespace w25q16
