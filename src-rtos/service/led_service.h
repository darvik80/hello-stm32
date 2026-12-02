#ifndef LED_SERVICE_H
#define LED_SERVICE_H

#include "driver/pin.h"
#include "led.h"
#include "service.h"

/**
 * @brief One GPIO LED, driven with edge-safe set/reset writes.
 *
 * Each write touches a single bit through the split set/reset registers, so
 * services sharing a port cannot corrupt each other's pins.
 */
class LedService final : public Service, public Led {
public:
    /**
     * @param[in] name        Stable label.
     * @param[in] pin         Line the LED sits on; board_init() has configured it as an output.
     * @param[in] active_low  true when logic 0 lights the LED (sink wiring).
     */
    LedService(const char* name, Pin pin, bool active_low);

    /** @brief Drive the LED to @p on. */
    void set(bool on) override;

    /** @brief Invert the LED. */
    void toggle();

    /** @brief Last commanded state. */
    bool on() const override { return on_; }

    const char* name() const override { return name_; }

private:
    const char* name_;
    Pin         pin_;
    bool        active_low_;
    bool        on_ = false;
};

#endif
