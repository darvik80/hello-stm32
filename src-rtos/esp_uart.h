#ifndef ESP_UART_H
#define ESP_UART_H

#include <cstdint>

/**
 * @brief USART3 transport to the ESP32-C3 AT module.
 *
 * Hardware: USART3 on PC10 (TX) / PC11 (RX), AF7, 115200 8N1. Reception is
 * interrupt-driven: the application's USART3 RX ISR calls rx_isr(), which copies
 * every byte into a fixed ring buffer, and getc() drains that buffer. A byte
 * burst is therefore never overrun, even while a process sleeps, which is what
 * an asynchronous HTTP server needs. The module stays free of the RTOS; the OS
 * glue (the ISR body and its wake-up event) lives in the application, and the AT
 * response model stays hardware-free in esp_at.*.
 */
namespace esp_uart {

/** @brief Enable clocks, configure PC10/PC11, and arm the receive interrupt. */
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
 * @brief USART3 receive-interrupt service: move a hardware byte into the buffer.
 *
 * Reads DR, which clears RXNE and a latched ORE, and appends the byte to the
 * ring. When the ring is already full the incoming byte is dropped so the
 * single-producer/single-consumer indices stay consistent. Call only from the
 * USART3 interrupt handler.
 */
void rx_isr();

} // namespace esp_uart

#endif
