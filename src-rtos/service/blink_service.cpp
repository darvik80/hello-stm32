#include "service/blink_service.h"

#include "service/led_service.h"

BlinkService::BlinkService(const char* name, LedService& led)
    : name_(name), led_(led)
{
}

void BlinkService::tick()
{
    led_.toggle();
}
