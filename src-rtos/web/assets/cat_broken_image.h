//------------------------------------------------------------------------------
/**
 * @file cat_broken_image.h
 * @brief The plasticine cat with a cracked STM32 board, served at GET /cat-broken.
 *
 * Image-to-image variant of the cat_image mascot; see cat_broken_image.cpp.
 * Kept as raw JPEG bytes so the pr3 HTTP server streams it as image/jpeg
 * without any decoder on the device. Used by the 404 page.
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
