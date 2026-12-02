#ifndef SCMRTOS_H
#define SCMRTOS_H

#include <cstdint>

//------------------------------------------------------------------------------
/**
 * @file scmRTOS.h
 * @brief Host stand-in for the kernel calls firmware sources make.
 *
 * Declared only for what the compiled units use, so application logic stays
 * testable without a scheduler: a test never waits on the clock, therefore
 * sleeping does nothing.
 */

namespace OS {

/** @brief No-op replacement for the RTOS delay. */
inline void sleep(uint32_t) {}

} // namespace OS

#endif // SCMRTOS_H
