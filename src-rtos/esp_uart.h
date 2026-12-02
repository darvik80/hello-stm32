#ifndef ESP_UART_H
#define ESP_UART_H

#include <cstdint>

#include "rx_ring.h"

/**
 * @brief Interrupt-driven USART3 transport to the ESP32-C3 AT module.
 *
 * One instance drives USART3 on PC10 (TX) / PC11 (RX), AF7, 8N1. The line rate
 * starts at 115200 and can be changed at runtime with set_baud(), provided the
 * module on the other end is switched in step.
 * Reception is interrupt-driven: the application's USART3 RX ISR calls
 * handle_rx_isr(), which forwards the byte to the active instance's ring buffer;
 * getc() drains that buffer. A byte burst is therefore never overrun, even while
 * a process sleeps, which is what an asynchronous HTTP server needs. The class
 * stays free of the RTOS; the OS glue (the ISR body and its wake-up event) lives
 * in the application.
 */
class EspUart {
public:
    /** @brief Enable clocks, configure PC10/PC11, arm the RX interrupt, and become the ISR target. */
    void init();

    /** @brief Transmit @p len bytes; reception proceeds independently via the ISR. */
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
     * @brief Buffer one hardware byte.
     *
     * Reads DR, which clears RXNE and a latched ORE, and appends the byte to the
     * ring. When the ring is full RxRing drops the incoming byte so the
     * single-producer/single-consumer indices stay consistent. Call only from the
     * USART3 interrupt handler.
     */
    void rx_isr();

    /** @brief Static ISR entry: forward one received byte to the active instance. */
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

private:
    static EspUart* s_active_;

    uint32_t baud_ = 115200u;

    // Single-producer (the RX ISR) / single-consumer (the AT process) byte buffer.
    RxRing rx_;
};

#endif
