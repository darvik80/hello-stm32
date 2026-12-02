//------------------------------------------------------------------------------
/**
 * @file cat_broken_image.h
 * @brief Raw JPEG bytes served at GET /cat-broken.
 *
 * Companion image of the 404 page; see cat_broken_image.cpp for how the blob
 * was produced. Streaming it keeps any JPEG decoder off the device.
 */
#ifndef CAT_BROKEN_IMAGE_H
#define CAT_BROKEN_IMAGE_H

namespace cat_broken_image {

/// @brief Pointer to the JPEG bytes.
extern const unsigned char data[];

/// @brief Length of data[] in bytes.
extern const unsigned int size;

} // namespace cat_broken_image

#endif // CAT_BROKEN_IMAGE_H
