#ifndef APPLET_APPLET_DISPATCH_H
#define APPLET_APPLET_DISPATCH_H

#include "applet/applet_abi.h"

namespace applet {

/**
 * @brief Where the http applet sends requests that belong to another applet.
 *
 * Implemented by the loader over the running applets. Kept as an interface so the
 * host tests can stand in for the applets without loading any image.
 */
class Dispatch {
public:
    virtual ~Dispatch() = default;

    /**
     * @brief Offer @p req to the running applets.
     * @return true when an applet answered it; false when none claimed it.
     */
    virtual bool dispatch(const AppletRequest& req) = 0;
};

} // namespace applet

#endif // APPLET_APPLET_DISPATCH_H
