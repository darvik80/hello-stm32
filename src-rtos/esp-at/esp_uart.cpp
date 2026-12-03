#include "esp_uart.h"

#include "driver/pin.h"
#include "driver/uart.h"
#include "stm32f4xx.h"

namespace {
constexpr uint32_t kPclk1Hz = 42'000'000u;   // APB1 clock (same domain as USART3)
constexpr uint32_t kBaud    = 115200u;

constexpr Uart   kUart{Uart::Instance::Usart3, kPclk1Hz};
constexpr Pin    kPinTx{Pin::Port::B, 10};  // USART3_TX (PB10 is the default USART3 pin)
constexpr Pin    kPinRx{Pin::Port::B, 11};  // USART3_RX
constexpr uint8_t kAf = 7;                  // AF7 = USART3 on PB10/PB11

// Cortex-M: a smaller number is more urgent. 14 keeps this ISR above the RTOS
// tick (254) and PendSV (255); the context switch itself is deferred to PendSV,
// so signaling an event flag from the handler is safe.
constexpr uint8_t kIrqPriority = 14;

// USART3_RX is a fixed DMA1 request: stream 1, channel 4 (RM0090 mapping).
DMA_Stream_TypeDef* const kDma = DMA1_Stream1;
constexpr uint32_t kDmaChannelSel = 4u << 25;   // CHSEL = 4
constexpr uint32_t kDmaFlags = DMA_LIFCR_CTCIF1 | DMA_LIFCR_CHTIF1
                             | DMA_LIFCR_CTEIF1 | DMA_LIFCR_CDMEIF1
                             | DMA_LIFCR_CFEIF1;
} // namespace

EspUart* EspUart::s_active_ = nullptr;

void EspUart::init()
{
    s_active_ = this;

    // Clocks: GPIOB for the two lines, USART3 for the peripheral, DMA1 for the stream.
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN;
    RCC->APB1ENR |= RCC_APB1ENR_USART3EN;
    if (strategy_ == RxStrategy::Dma)
        RCC->AHB1ENR |= RCC_AHB1ENR_DMA1EN;

    kPinTx.configure_af(kAf, Pin::Speed::VeryHigh);
    kPinRx.configure_af(kAf, Pin::Speed::VeryHigh, Pin::Pull::Up);   // idle-high line

    if (strategy_ == RxStrategy::Dma) {
        dma_rx_.reset();
        init_dma();
        kUart.begin(kBaud, Uart::RxMode::Dma);
        (void)USART3->SR;   // drop a latched IDLE/ORE before the first burst
        (void)USART3->DR;
        start_dma();
    } else {
        rx_.reset();
        // 8N1 at 115200, RXNEIE on: the ISR wakes on every received byte.
        kUart.begin(kBaud, Uart::RxMode::Interrupt);
    }

    NVIC_SetPriority(USART3_IRQn, kIrqPriority);
    NVIC_EnableIRQ(USART3_IRQn);
}

void EspUart::init_dma()
{
    stop_dma();

    // 8-bit peripheral and memory transfers, memory increment, circular,
    // peripheral-to-memory. No transfer interrupts: the USART IDLE IRQ syncs
    // the ring, and the stream's TC flag is inspected there.
    kDma->CR = kDmaChannelSel | DMA_SxCR_MINC | DMA_SxCR_CIRC;
    kDma->PAR = reinterpret_cast<uint32_t>(&USART3->DR);
    DMA1->LIFCR = kDmaFlags;
}

void EspUart::start_dma()
{
    stop_dma();
    kDma->M0AR = reinterpret_cast<uint32_t>(dma_rx_.buffer());
    kDma->NDTR = dma_rx_.capacity();
    DMA1->LIFCR = kDmaFlags;
    kDma->CR |= DMA_SxCR_EN;
}

void EspUart::stop_dma()
{
    kDma->CR &= ~DMA_SxCR_EN;
    while (kDma->CR & DMA_SxCR_EN)
        ;
}

void EspUart::sync_dma()
{
    const bool full_lap = (DMA1->LISR & DMA_LISR_TCIF1) != 0;
    dma_rx_.sync(static_cast<uint16_t>(kDma->NDTR), full_lap);
    DMA1->LIFCR = kDmaFlags;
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
    if (strategy_ == RxStrategy::Dma) {
        const uint32_t primask = __get_PRIMASK();
        __disable_irq();
        stop_dma();
        dma_rx_.reset();
        (void)USART3->SR;   // read SR then DR clears IDLE and a latched ORE
        (void)USART3->DR;
        start_dma();
        __set_PRIMASK(primask);
        return;
    }

    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    rx_.reset();
    __set_PRIMASK(primask);

    // Discard any byte still in the hardware (read() consumes RXNE and ORE).
    char stale;
    while (kUart.read(stale))
        ;
}

void EspUart::poll_rx()
{
    if (strategy_ != RxStrategy::Dma)
        return;
    // The IDLE interrupt syncs only at the end of a burst; a longer unbroken stream would
    // lap the 2 KiB ring before that. The consumer calls this every service pass to sync too.
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    sync_dma();
    __set_PRIMASK(primask);
}

bool EspUart::getc(char& out)
{
    if (strategy_ == RxStrategy::Dma)
        return dma_rx_.pop(out);
    return rx_.pop(out);
}

void EspUart::rx_isr()
{
    if (strategy_ == RxStrategy::Interrupt) {
        char c;
        if (kUart.read(c))
            rx_.push(static_cast<uint8_t>(c));   // a full ring drops the newest byte
        return;
    }

    // DMA mode: the USART interrupt only marks a burst end. Reading DR clears
    // IDLE (and a latched ORE); the stream has already drained the data bytes.
    const uint32_t sr = USART3->SR;
    if (sr & USART_SR_IDLE) {
        (void)USART3->DR;
        sync_dma();
    } else if (sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
        (void)USART3->DR;
        sync_dma();
    }
}

uint32_t EspUart::rx_dropped() const
{
    return strategy_ == RxStrategy::Dma ? dma_rx_.dropped() : 0;
}

void EspUart::handle_rx_isr()
{
    if (s_active_)
        s_active_->rx_isr();
}
