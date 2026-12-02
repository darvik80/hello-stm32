#ifndef SERVICE_H
#define SERVICE_H

/**
 * @brief A named device capability that processes and routes call into.
 *
 * A service owns its hardware and its policy; callers never touch registers.
 * Instances are static objects wired explicitly at construction - no heap, no
 * registry, no runtime allocation. Implementations live in service/.
 */
class Service {
public:
    virtual ~Service() = default;

    /** @brief Stable label for logs and status reporting. */
    virtual const char* name() const = 0;
};

#endif
