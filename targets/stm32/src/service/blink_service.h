#ifndef BLINK_SERVICE_H
#define BLINK_SERVICE_H

#include "service.h"

class LedService;

/**
 * @brief Periodic blink of one LED.
 *
 * The owning process supplies the cadence (an event-flag wait or OS::sleep) and
 * calls tick() once per half-cycle; the service only owns the LED it blinks.
 */
class BlinkService final : public Service {
public:
    /**
     * @param[in] name  Stable label.
     * @param[in] led   LED to invert on every tick.
     */
    BlinkService(const char* name, LedService& led);

    /** @brief Advance one half-cycle: invert the LED. */
    void tick();

    const char* name() const override { return name_; }

private:
    const char* name_;
    LedService& led_;
};

#endif
