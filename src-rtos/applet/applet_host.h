#ifndef APPLET_APPLET_HOST_H
#define APPLET_APPLET_HOST_H

/**
 * @file applet_host.h
 * @brief The services the core offers to applets (AppletHost), backed by the transport and the volumes.
 *
 * Firmware only: it uses the RTOS mutex and the transport. The volume lock is shared
 * by every caller of the on-board and microSD volumes, so a volume operation never
 * interleaves with another one, whichever process asks.
 */

#include <scmRTOS.h>

#include "applet/applet_abi.h"
#include "applet/applet_dispatch.h"
#include "led.h"
#include "web_transport.h"

namespace applet_host {

/** @brief Connect the host services to the transport the HTTP server answers on. Call once, before serving. */
void bind(WebTransport& transport, Led& led, applet::Dispatch& dispatch) noexcept;

/** @brief Record the access point and station IP the board joined. Copied; call after open(). */
void set_station(const char* ssid, const char* ip) noexcept;

/** @brief The services table handed to every applet. Valid for the life of the program. */
const AppletHost* api() noexcept;

/** @brief Serialises every volume operation (on-board flash and microSD). */
OS::TMutex& volume_lock() noexcept;

/**
 * @brief Called by the core after an applet returns. Releases a file the applet
 * left open, so one bad applet cannot hold the flash volume.
 */
void end_request() noexcept;

} // namespace applet_host

#endif // APPLET_APPLET_HOST_H
