#ifndef PIN_H
#define PIN_H

#include <cstdint>

#include "stm32f4xx.h"

/**
 * @brief One GPIO line, addressed by port letter and pin number.
 *
 * A pin is a single typed value instead of a (GPIO_TypeDef*, uint8_t) pair, so a
 * binding like "the web LED is PA1" is written once and cannot drift. The mode,
 * speed, pull and alternate function are named at the call site instead of being
 * expressed as shifted magic numbers, and every output write goes through the
 * set/reset registers one bit at a time, so two pins on the same port never
 * clobber each other.
 *
 * The functions are inline: the class is a thin value type over the CMSIS
 * registers and costs no code when it disappears into the call site.
 */
class Pin {
public:
    /** @brief GPIO port the line belongs to. */
    enum class Port : uint8_t { A, B, C, D, E };

    /** @brief Multiplexing mode, matching the MODER field encoding. */
    enum class Mode : uint8_t { Input, Output, Alternate, Analog };

    /** @brief Output slew rate, matching the OSPEEDR field encoding. */
    enum class Speed : uint8_t { Low, Medium, High, VeryHigh };

    /** @brief Internal pull resistor, matching the PUPDR field encoding. */
    enum class Pull : uint8_t { None, Up, Down };

    constexpr Pin() = default;

    /**
     * @param[in] port    GPIO port.
     * @param[in] number  Pin index inside the port, 0..15.
     */
    constexpr Pin(Port port, uint8_t number)
        : port_(port), number_(number)
    {
    }

    /** @brief Port the line belongs to. */
    Port port() const { return port_; }

    /** @brief Pin index inside the port. */
    uint8_t number() const { return number_; }

    /**
     * @brief Put the line into @p mode as a push-pull pin.
     * @param[in] mode   Input, output, alternate function or analog.
     * @param[in] speed  Output slew rate; ignored for inputs.
     * @param[in] pull   Internal pull resistor.
     */
    void configure(Mode mode, Speed speed = Speed::Low, Pull pull = Pull::None) const
    {
        GPIO_TypeDef* const g   = gpio(port_);
        const uint32_t     pos = 2u * number_;

        g->MODER   = (g->MODER   & ~(3u << pos)) | (static_cast<uint32_t>(mode)  << pos);
        g->OSPEEDR = (g->OSPEEDR & ~(3u << pos)) | (static_cast<uint32_t>(speed) << pos);
        g->PUPDR   = (g->PUPDR   & ~(3u << pos)) | (static_cast<uint32_t>(pull)  << pos);
        g->OTYPER &= ~(1u << number_);            // push-pull
    }

    /**
     * @brief Hand the line to peripheral alternate function @p af (0..15).
     * @param[in] af     Alternate function number, e.g. 7 for USART2/3.
     * @param[in] speed  Output slew rate.
     * @param[in] pull   Internal pull resistor.
     */
    void configure_af(uint8_t af, Speed speed = Speed::Low, Pull pull = Pull::None) const
    {
        configure(Mode::Alternate, speed, pull);

        GPIO_TypeDef* const g   = gpio(port_);
        const uint32_t     pos = 4u * (number_ % 8);
        g->AFR[number_ / 8] =
            (g->AFR[number_ / 8] & ~(0xFu << pos)) | ((af & 0xFu) << pos);
    }

    /** @brief Drive the line high or low through the atomic set/reset registers. */
    void write(bool high) const
    {
        GPIO_TypeDef* const g    = gpio(port_);
        const uint16_t      mask = static_cast<uint16_t>(1u << number_);
        if (high)
            g->BSRRL = mask;
        else
            g->BSRRH = mask;
    }

private:
    static GPIO_TypeDef* gpio(Port p)
    {
        switch (p) {
            case Port::A: return GPIOA;
            case Port::B: return GPIOB;
            case Port::C: return GPIOC;
            case Port::D: return GPIOD;
            case Port::E: return GPIOE;
        }
        return GPIOA;
    }

    Port    port_   = Port::A;
    uint8_t number_ = 0;
};

#endif
