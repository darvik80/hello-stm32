#include "esp_uart.h"

#include "stm32f4xx.h"

namespace {
constexpr uint32_t kPclk1Hz = 42000000u;   // APB1 clock (same domain as USART2)
constexpr uint32_t kBaud    = 115200u;

// Single-producer (the RX ISR) / single-consumer (the AT process) byte buffer.
// A power-of-two size lets the indices wrap by masking instead of modulo. 1 KiB
// comfortably holds an inbound HTTP request received while the consumer is busy.
constexpr uint16_t kRxSize = 1024;         // must be a power of two
constexpr uint16_t kRxMask = kRxSize - 1;

volatile uint8_t  rx_buf[kRxSize];
volatile uint32_t rx_head;   // written by rx_isr(), read by getc()
volatile uint32_t rx_tail;   // written by getc(), read by rx_isr()
} // namespace

void esp_uart::init()
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOCEN;
    RCC->APB1ENR |= RCC_APB1ENR_USART3EN;

    // PC10 = USART3_TX, PC11 = USART3_RX, both alternate function AF7.
    // MODER pin10 = bits 20-21, pin11 = bits 22-23 (value 2 = alternate).
    GPIOC->MODER = (GPIOC->MODER & ~((3u << 20) | (3u << 22)))
                 | (2u << 20) | (2u << 22);
    GPIOC->OTYPER &= ~((1u << 10) | (1u << 11));            // push-pull
    GPIOC->OSPEEDR |= (3u << 20) | (3u << 22);              // high speed
    GPIOC->PUPDR = (GPIOC->PUPDR & ~(3u << 22)) | (1u << 22);   // RX pull-up
    // AFR[1] covers pins 8-15: pin10 -> bits 8-11, pin11 -> bits 12-15.
    GPIOC->AFR[1] = (GPIOC->AFR[1] & ~((0xFu << 8) | (0xFu << 12)))
                  | (7u << 8) | (7u << 12);

    rx_head = 0;
    rx_tail = 0;

    USART3->CR1 = 0;
    USART3->CR2 = 0;
    USART3->CR3 = 0;
    USART3->BRR = (kPclk1Hz + kBaud / 2) / kBaud;
    // RXNEIE raises an interrupt on every received byte so the ISR can buffer it.
    USART3->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE | USART_CR1_UE;

    // Keep the ISR no more urgent than the scmRTOS system timer so its OS calls
    // are safe; the lowest-priority PendSV still performs the deferred switch.
    NVIC_SetPriority(USART3_IRQn, 14);
    NVIC_EnableIRQ(USART3_IRQn);
}

void esp_uart::write(const char* data, uint16_t len)
{
    while (len--) {
        while (!(USART3->SR & USART_SR_TXE))
            ;
        USART3->DR = static_cast<uint8_t>(*data++);
    }
    while (!(USART3->SR & USART_SR_TC))      // wait for the last byte to leave
        ;
}

void esp_uart::flush_rx()
{
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    rx_head = 0;
    rx_tail = 0;
    __set_PRIMASK(primask);

    // Discard any byte still sitting in the hardware (reading DR clears RXNE/ORE).
    while (USART3->SR & USART_SR_RXNE)
        (void)USART3->DR;
}

bool esp_uart::getc(char& out)
{
    if (rx_head == rx_tail)
        return false;
    out = static_cast<char>(rx_buf[rx_tail & kRxMask]);
    ++rx_tail;
    return true;
}

void esp_uart::rx_isr()
{
    const uint32_t sr = USART3->SR;
    if (!(sr & (USART_SR_RXNE | USART_SR_ORE)))
        return;

    const uint8_t byte = static_cast<uint8_t>(USART3->DR);   // clears RXNE/ORE
    if (!(sr & USART_SR_RXNE))
        return;                                              // overrun only: byte lost in HW

    if (rx_head - rx_tail < kRxSize) {   // room left: append; otherwise drop newest
        rx_buf[rx_head & kRxMask] = byte;
        ++rx_head;
    }
}
