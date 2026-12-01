//------------------------------------------------------------------------------
/**
 * @file favicon_image.h
 * @brief The site favicon (mascot face) as a multi-size ICO blob in FLASH.
 *
 * Raw ICO bytes so the pr3 HTTP server can stream it as image/x-icon at
 * GET /favicon.ico without any encoder on the device. See favicon_image.cpp.
 */
#ifndef FAVICON_IMAGE_H
#define FAVICON_IMAGE_H

namespace favicon_image {

/// @brief Pointer to the ICO bytes.
extern const unsigned char data[];

/// @brief Length of data[] in bytes.
extern const unsigned int size;

} // namespace favicon_image

#endif // FAVICON_IMAGE_H
