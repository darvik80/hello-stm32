#ifndef LED_H
#define LED_H

/**
 * @brief An indicator output that services and the web layer may drive.
 *
 * Keeps consumers independent of how a lamp is wired: the firmware binds this to
 * LedService and its GPIO registers. Implementations answer set() cheaply and
 * remember the last commanded state.
 */
class Led {
public:
    virtual ~Led() = default;

    /** @brief Drive the indicator to @p on. */
    virtual void set(bool on) = 0;

    /** @brief Last commanded state. */
    virtual bool on() const = 0;
};

#endif
