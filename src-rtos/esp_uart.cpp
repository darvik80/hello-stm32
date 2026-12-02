#include "esp_uart.h"

#include "driver/pin.h"
#include "driver/uart.h"
#include "stm32f4xx.h"

namespace {
constexpr uint32_t kPclk1Hz = 42'000'000u;   // APB1 clock (same domain as USART3)
constexpr uint32_t kBaud    = 115200u;

constexpr Uart   kUart{Uart::Instance::Usart3, kPclk1Hz};
constexpr Pin    kPinTx{Pin::Port::C, 10};  // USART3_TX
constexpr Pin    kPinRx{Pin::Port::C, 11};  // USART3_RX
constexpr uint8_t kAf = 7;                  // AF7 = USART3 on PC10/PC11

// Cortex-M: a smaller number is more urgent. 14 keeps this ISR above the RTOS
// tick (254) and PendSV (255); the context switch itself is deferred to PendSV,
// so signaling an event flag from the handler is safe.
constexpr uint8_t kIrqPriority = 14;
} // namespace

EspUart* EspUart::s_active_ = nullptr;

void EspUart::init()
{
    s_active_ = this;

    // Clocks: GPIOC for the two lines, USART3 for the peripheral.
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOCEN;
    RCC->APB1ENR |= RCC_APB1ENR_USART3EN;

    kPinTx.configure_af(kAf, Pin::Speed::VeryHigh);
    kPinRx.configure_af(kAf, Pin::Speed::VeryHigh, Pin::Pull::Up);   // idle-high line

    rx_.reset();

    // 8N1 at 115200, RXNEIE on: the ISR wakes on every received byte.
    kUart.begin(kBaud, true);

    NVIC_SetPriority(USART3_IRQn, kIrqPriority);
    NVIC_EnableIRQ(USART3_IRQn);
}

void EspUart::set_baud(uint32_t baud)
{
    baud_ = baud;
    kUart.set_baud(baud);
}

void EspUart::write(const char* data, uint16_t len)
{
    kUart.write(data, len);
}

void EspUart::flush_rx()
{
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    rx_.reset();
    __set_PRIMASK(primask);

    // Discard any byte still in the hardware (read() consumes RXNE and ORE).
    char stale;
    while (kUart.read(stale))
        ;
}

bool EspUart::getc(char& out)
{
    return rx_.pop(out);
}

void EspUart::rx_isr()
{
    char c;
    if (kUart.read(c))
        rx_.push(static_cast<uint8_t>(c));   // a full ring drops the newest byte
}

void EspUart::handle_rx_isr()
{
    if (s_active_)
        s_active_->rx_isr();
}
