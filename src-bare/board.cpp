#include "board.h"

#include "pin.h"
#include "stm32f4xx.h"

namespace {

constexpr uint32_t kSysclkHz = 168000000u;
constexpr uint32_t kPclk1Hz  = 42000000u;   // APB1 = SYSCLK / 4
constexpr uint32_t kUartBaud = 115200u;
constexpr uint8_t  kUart2Af  = 7;           // AF7 = USART2 on PA2/PA3

constexpr uint32_t kLeds = 0xFu << 12;      // the header lines PD12..PD15

// Indicator lines on the GPIO headers, named where they are bound instead of
// buried in shifts. The board has a single user LED: D2 on PA1 below.
constexpr Pin kLedPins[] = {
    {Pin::Port::D, 12},
    {Pin::Port::D, 13},
    {Pin::Port::D, 14},
    {Pin::Port::D, 15},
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

    // The four header indicator lines as general purpose outputs.
    for (const Pin& pin : kLedPins)
        pin.configure(Pin::Mode::Output);

    // D2, the only on-board LED, is on PA1 in sink mode: it lights when the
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

    // 8N1, no flow control: CR1 keeps only the enables.
    USART2->CR1 = 0;
    USART2->CR2 = 0;
    USART2->CR3 = 0;
    // BRR carries USARTDIV in 1/16 bit units, i.e. fCK / baud rounded to nearest.
    USART2->BRR = (kPclk1Hz + kUartBaud / 2) / kUartBaud;
    USART2->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

} // namespace

extern "C" void board_init(void)
{
    // The hard-float ABI assumes a working FPU.
    SCB->CPACR |= (3UL << (10 * 2)) | (3UL << (11 * 2));

    init_clocks();
    init_leds();
    init_uart();
}

extern "C" void uart_putc(char c)
{
    while (!(USART2->SR & USART_SR_TXE))
        ;
    USART2->DR = static_cast<uint8_t>(c);
}

extern "C" void uart_write(const char *data, size_t len)
{
    while (len--)
        uart_putc(*data++);
}

extern "C" void delay_ms(unsigned int ms)
{
    SysTick->CTRL = 0;
    SysTick->LOAD = kSysclkHz / 1000 - 1;
    SysTick->VAL = 0;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_ENABLE_Msk;

    while (ms--)
    {
        while (!(SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk))
            ;
    }

    SysTick->CTRL = 0;
}

extern "C" void led_toggle(void)
{
    GPIOD->ODR ^= kLeds;
}
