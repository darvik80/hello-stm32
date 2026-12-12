#include "service/led_service.h"

LedService::LedService(const char* name, Pin pin, bool active_low)
    : name_(name), pin_(pin), active_low_(active_low)
{
}

void LedService::set(bool on)
{
    on_ = on;
    pin_.write(active_low_ ? !on : on);
}

void LedService::toggle()
{
    set(!on_);
}
