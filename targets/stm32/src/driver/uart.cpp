#include "driver/uart.h"

USART_TypeDef* Uart::regs(Instance i) noexcept
{
    switch (i) {
        case Instance::Usart1: return USART1;
        case Instance::Usart2: return USART2;
        case Instance::Usart3: return USART3;
        case Instance::Uart4:  return UART4;
        case Instance::Uart5:  return UART5;
        case Instance::Usart6: return USART6;
    }
    return USART3;
}

void Uart::begin(uint32_t baud, RxMode rx) const noexcept
{
    USART_TypeDef* const u = regs(instance_);

    u->CR1 = 0;   // disabled; 8 data bits, no parity (M = PCE = 0)
    u->CR2 = 0;   // one stop bit
    u->CR3 = 0;   // no flow control

    set_baud(baud);

    const uint16_t rx_enable =
        rx == RxMode::Interrupt ? USART_CR1_RXNEIE :
        rx == RxMode::Dma       ? USART_CR1_IDLEIE  : 0u;

    u->CR3 = rx == RxMode::Dma ? USART_CR3_DMAR : 0u;
    u->CR1 |= USART_CR1_TE | USART_CR1_RE | rx_enable | USART_CR1_UE;   // keeps OVER8 from set_baud
}

void Uart::set_baud(uint32_t baud) const noexcept
{
    // The divider c = fCK / baud counts bit times: OVER16 encodes it as
    // USARTDIV in 1/16 units (BRR = c), OVER8 in 1/8 units (mantissa at
    // BRR[15:4], three fraction bits at BRR[2:0]). OVER8 is required below a
    // 16-clock divider, which doubles the ceiling to fCK/8.
    USART_TypeDef* const u   = regs(instance_);
    const uint32_t       div = (pclk_hz_ + baud / 2) / baud;
    const bool           over8 = div < 16;

    // OVER8 may only change while the peripheral is disabled.
    const uint32_t cr1 = u->CR1;
    u->CR1 = cr1 & ~USART_CR1_UE;
    u->BRR = over8 ? ((div / 8) << 4) | (div % 8) : div;
    u->CR1 = (cr1 & ~(USART_CR1_OVER8 | USART_CR1_UE))
           | (over8 ? USART_CR1_OVER8 : 0u)
           | (cr1 & USART_CR1_UE);
}

void Uart::write_byte(char c) const noexcept
{
    USART_TypeDef* const u = regs(instance_);
    while (!(u->SR & USART_SR_TXE))
        ;
    u->DR = static_cast<uint8_t>(c);
}

void Uart::write(const char* data, size_t len) const noexcept
{
    for (size_t i = 0; i < len; ++i)
        write_byte(data[i]);

    while (!(regs(instance_)->SR & USART_SR_TC))   // last byte left the shifter
        ;
}

bool Uart::read(char& out) const noexcept
{
    USART_TypeDef* const u  = regs(instance_);
    const uint32_t       sr = u->SR;
    if (!(sr & (USART_SR_RXNE | USART_SR_ORE)))
        return false;

    const char byte = static_cast<char>(u->DR);   // clears RXNE and ORE
    if (!(sr & USART_SR_RXNE))
        return false;                              // overrun only: byte lost in HW
    out = byte;
    return true;
}
