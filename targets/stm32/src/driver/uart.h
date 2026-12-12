#ifndef UART_H
#define UART_H

#include <cstddef>
#include <cstdint>

#include "stm32f4xx.h"

/**
 * @brief One USART peripheral behind named operations.
 *
 * Call sites read as "USART3 at 460800 bit/s, RX by DMA" instead of poking
 * CR1/CR2/CR3 and BRR: the 8N1 frame, the divisor rounding and the
 * TXE/TC/RXNE handshakes live here. The object holds only the instance and its
 * clock, so it is a constexpr namespace-scope value; GPIO clocks, pin routing
 * and the peripheral clock enable stay at the binding site, where their names
 * are already spelled out.
 */
class Uart {
public:
    /** @brief Peripheral instance. */
    enum class Instance : uint8_t { Usart1, Usart2, Usart3, Uart4, Uart5, Usart6 };

    /** @brief How received bytes reach the application. */
    enum class RxMode : uint8_t {
        Polled,     ///< No receive interrupt; the caller polls read().
        Interrupt,  ///< RXNEIE: one interrupt per received byte.
        Dma,        ///< CR3.DMAR: the stream drains DR, IDLEIE marks a burst end.
    };

    /**
     * @param[in] instance  Which USART.
     * @param[in] pclk_hz   Clock feeding it: APB1 for USART2/3 and UART4/5,
     *                      APB2 for USART1/6.
     */
    constexpr Uart(Instance instance, uint32_t pclk_hz) noexcept
        : instance_(instance), pclk_hz_(pclk_hz)
    {
    }

    /**
     * @brief Enable the transmitter and receiver as 8N1 at @p baud.
     * @param[in] baud  Line rate in bit/s.
     * @param[in] rx    Receive trigger; the DMA stream itself is set up by the
     *                  caller, this only routes the peripheral to it.
     */
    void begin(uint32_t baud, RxMode rx = RxMode::Polled) const noexcept;

    /** @brief Recompute BRR for @p baud without resetting the peripheral. */
    void set_baud(uint32_t baud) const noexcept;

    /** @brief Transmit bytes, then wait for the last one to leave the shifter. */
    void write(const char* data, size_t len) const noexcept;

    /** @brief Transmit one byte, waiting only for the data register to empty. */
    void write_byte(char c) const noexcept;

    /**
     * @brief Take one received byte, clearing RXNE and a latched overrun.
     * @param[out] out  Receives the byte when a fresh one arrived.
     * @return true on a fresh byte; false when nothing arrived (a stale byte
     *         from an overrun-only status is still consumed and dropped).
     */
    [[nodiscard]] bool read(char& out) const noexcept;

private:
    /** @brief Register block of @p i. */
    static USART_TypeDef* regs(Instance i) noexcept;

    Instance instance_;
    uint32_t pclk_hz_;
};

#endif
