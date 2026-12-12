#include "board/board.h"

#include "driver/pin.h"
#include "driver/uart.h"
#include "stm32f4xx.h"

namespace {

constexpr uint32_t kPclk1Hz       = 42'000'000u;   // APB1 = SYSCLK / 4
constexpr uint32_t kUartBaud      = 115200u;
constexpr uint8_t  kUart2Af       = 7;             // AF7 = USART2 on PA2/PA3
constexpr uint8_t  kUart2IrqPrio  = 14;            // Above SysTick/PendSV; safe for RTOS wakeups.
constexpr uint32_t kConsoleRxCap  = 512u;          // Power of two; SPSC ring filled by USART2 ISR.

constexpr Uart kUart2{Uart::Instance::Usart2, kPclk1Hz};

CCMRAM_BSS volatile uint8_t  g_console_rx_buf[kConsoleRxCap];
volatile uint32_t            g_console_rx_head = 0;
volatile uint32_t            g_console_rx_tail = 0;
void                       (*g_console_rx_wake)(void*) = nullptr;
void*                        g_console_rx_ctx          = nullptr;

// Indicator line on the GPIO header: PD12 (heartbeat). The board has a single
// user LED: D2 on PA1 below.
constexpr Pin kLedPins[] = {
    {Pin::Port::D, 12},
};
constexpr Pin kLedWeb{Pin::Port::A, 1};    // D2, the only on-board LED
constexpr Pin kUart2Tx{Pin::Port::A, 2};
constexpr Pin kUart2Rx{Pin::Port::A, 3};

void init_clocks()
{
    // 8 MHz HSE -> PLL -> 168 MHz SYSCLK (VCO = 336 MHz).
    constexpr uint32_t PLL_M = 8;
    constexpr uint32_t PLL_N = 336;
    constexpr uint32_t PLL_P = 2;
    constexpr uint32_t PLL_Q = 7;

    RCC->CR |= RCC_CR_HSEON;
    while (!(RCC->CR & RCC_CR_HSERDY))
        ;

    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    PWR->CR |= PWR_CR_VOS;

    RCC->CFGR |= RCC_CFGR_HPRE_DIV1
              |  RCC_CFGR_PPRE2_DIV2
              |  RCC_CFGR_PPRE1_DIV4;

    RCC->PLLCFGR = RCC_PLLCFGR_PLLSRC_HSE
                 | PLL_M
                 | (PLL_N << 6)
                 | (((PLL_P >> 1) - 1) << 16)
                 | (PLL_Q << 24);

    RCC->CR |= RCC_CR_PLLON;
    while (!(RCC->CR & RCC_CR_PLLRDY))
        ;

    // 5 wait states are required for 168 MHz.
    FLASH->ACR = FLASH_ACR_PRFTEN
               | FLASH_ACR_ICEN
               | FLASH_ACR_DCEN
               | FLASH_ACR_LATENCY_5WS;

    RCC->CFGR &= ~RCC_CFGR_SW;
    RCC->CFGR |= RCC_CFGR_SW_PLL;
    while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL)
        ;
}

void init_leds()
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIODEN | RCC_AHB1ENR_GPIOAEN;

    // The header indicator lines as general purpose outputs.
    for (const Pin& pin : kLedPins)
        pin.configure(Pin::Mode::Output);

    // D2, the web-controlled LED, is on PA1 in sink mode: it lights when the
    // pin is pulled low. Drive it as a push-pull output and release it high so
    // the LED starts off. PA1 is otherwise unused (USART2 sits on PA2/PA3).
    kLedWeb.configure(Pin::Mode::Output);
    kLedWeb.write(true);
}

void init_uart()
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;

    // PA2 -> TX, PA3 -> RX on USART2's alternate function; RX idles high.
    kUart2Tx.configure_af(kUart2Af, Pin::Speed::VeryHigh);
    kUart2Rx.configure_af(kUart2Af, Pin::Speed::VeryHigh, Pin::Pull::Up);

    kUart2.begin(kUartBaud, Uart::RxMode::Interrupt);
    NVIC_SetPriority(USART2_IRQn, kUart2IrqPrio);
    NVIC_EnableIRQ(USART2_IRQn);
}

} // namespace

extern "C" void USART2_IRQHandler(void)
{
    char c = 0;
    bool got = false;
    while (kUart2.read(c)) {
        if (g_console_rx_head - g_console_rx_tail < kConsoleRxCap) {
            g_console_rx_buf[g_console_rx_head & (kConsoleRxCap - 1u)] = static_cast<uint8_t>(c);
            ++g_console_rx_head;
        }
        got = true;
    }
    if (got && g_console_rx_wake) {
        g_console_rx_wake(g_console_rx_ctx);
    }
}

extern "C" void board_init(void)
{
    // The hard-float ABI assumes a working FPU.
    SCB->CPACR |= (3UL << (10 * 2)) | (3UL << (11 * 2));

    init_clocks();
    init_leds();
    init_uart();
}

extern "C" void uart_write(const char *data, size_t len)
{
    kUart2.write(data, len);
}

extern "C" size_t uart_read(uint8_t *dst, size_t cap)
{
    size_t n = 0;
    while (n < cap && g_console_rx_head != g_console_rx_tail) {
        dst[n++] = g_console_rx_buf[g_console_rx_tail & (kConsoleRxCap - 1u)];
        ++g_console_rx_tail;
    }
    return n;
}

extern "C" void uart_set_rx_wake(void (*cb)(void *ctx), void *ctx)
{
    g_console_rx_ctx  = ctx;
    g_console_rx_wake = cb;
}
