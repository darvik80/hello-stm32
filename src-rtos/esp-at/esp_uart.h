#ifndef ESP_UART_H
#define ESP_UART_H

#include <cstdint>
#include <new>

#include "utils/dma_rx_ring.h"
#include "utils/rx_ring.h"

/**
 * @brief USART3 transport to the ESP32-C3 AT module with a selectable RX path.
 *
 * One instance drives USART3 on PB10 (TX) / PB11 (RX), AF7, 8N1. The line rate
 * starts at 115200 and can be changed at runtime with set_baud(), provided the
 * module on the other end is switched in step.
 *
 * Two receive strategies sit behind the same getc() interface:
 *   - Interrupt: an RXNE interrupt per byte appends it to a 1 KiB ring; the
 *     wake-up latency is one byte.
 *   - Dma: a circular DMA1 Stream1 / Channel 4 stream writes straight into the
 *     DmaRxRing, and the USART IDLE interrupt fires once per byte burst, so the
 *     CPU sees one interrupt per gap instead of one per byte. The buffer is
 *     2 KiB, enough for the largest +IPD payload the module sends.
 *
 * The class stays free of the RTOS; the OS glue (the ISR body and its wake-up
 * event) lives in the application and is the same for both strategies.
 */
class EspUart {
public:
    /** @brief Which side moves received bytes out of DR. */
    enum class RxStrategy : uint8_t { Interrupt, Dma };

    /**
     * @param[in] strategy  Receive path used after init().
     */
    explicit EspUart(RxStrategy strategy = RxStrategy::Interrupt) noexcept
        : strategy_(strategy)
    {
        if (strategy_ == RxStrategy::Dma) {
            new (&dma_rx_) DmaRxRing();
        } else {
            new (&rx_) RxRing();
        }
    }

    /** @brief Enable clocks, configure PB10/PB11, arm the selected RX path, and become the ISR target. */
    void init();

    /** @brief Transmit @p len bytes; reception proceeds independently. */
    void write(const char* data, uint16_t len);

    /** @brief Drop every buffered byte and clear a latched overrun error. */
    void flush_rx();

    /**
     * @brief Pop one buffered byte, if any.
     * @param[out] out  Receives the byte when the buffer was non-empty.
     * @return true when a byte was read, false when the buffer was empty.
     */
    bool getc(char& out);

    /**
     * @brief Sync the DMA receive ring with the stream position from the consumer side.
     *
     * Call before draining with getc() so a long unbroken burst cannot lap the ring
     * between two IDLE interrupts. A no-op in Interrupt mode.
     */
    void poll_rx();

    /**
     * @brief Handle the USART3 interrupt.
     *
     * In Interrupt mode this reads DR and appends the byte to the ring. In Dma
     * mode the interrupt marks a burst end: it clears IDLE and advances the
     * producer index by the bytes the stream wrote since the previous sync.
     * Call only from the USART3 interrupt handler.
     */
    void rx_isr();

    /** @brief Static ISR entry: forward the USART3 interrupt to the active instance. */
    static void handle_rx_isr();

    /**
     * @brief Change the line rate without resetting the peripheral.
     *
     * Writes BRR from the APB1 clock; the caller must switch the peer to the same
     * rate and is responsible for discarding the bytes exchanged around the change.
     *
     * @param[in] baud  Target rate in bit/s.
     */
    void set_baud(uint32_t baud);

    /** @brief Current line rate in bit/s. */
    uint32_t baud() const { return baud_; }

    /** @brief Receive path selected at construction. */
    RxStrategy strategy() const { return strategy_; }

    /** @brief Bytes the DMA overwrote before the consumer read them. */
    uint32_t rx_dropped() const;

private:
    static EspUart* s_active_;

    void init_dma();
    void start_dma();
    void stop_dma();
    void sync_dma();

    RxStrategy strategy_;

    uint32_t baud_ = 115200u;

    // Only one RX strategy is active at a time; share storage between the two rings.
    union {
        RxRing    rx_;     ///< Byte-interrupt path: producer is the RX ISR.
        DmaRxRing dma_rx_; ///< DMA path: producer is DMA1 Stream1, index advanced per burst.
    };
};

#endif
