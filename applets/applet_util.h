#ifndef APPLET_UTIL_H
#define APPLET_UTIL_H

/**
 * @file applet_util.h
 * @brief Helpers shared by the applets. Header-only; uses only the string functions
 *        the applet runtime provides (applet_rt.c).
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace applet_util {

/**
 * @brief Compare a presented token with the expected one, without an early exit on
 *        the first mismatching byte. False when @p want is empty.
 */
inline bool same_token(const char* got, const char* want) noexcept
{
    const size_t n = std::strlen(want);
    if (n == 0 || std::strlen(got) != n) return false;
    unsigned diff = 0;
    for (size_t i = 0; i < n; ++i)
        diff |= static_cast<unsigned>(static_cast<unsigned char>(got[i] ^ want[i]));
    return diff == 0;
}

/**
 * @brief Fixed-capacity text builder. Never writes past @p cap; text that does not fit
 *        is dropped and ok() turns false.
 */
class Text {
public:
    Text(char* buf, size_t cap) noexcept : buf_(buf), cap_(cap)
    {
        if (cap_ > 0) buf_[0] = '\0';
    }

    Text& add(const char* s) noexcept
    {
        while (*s) push(*s++);
        return *this;
    }

    Text& add_uint(uint32_t v) noexcept
    {
        char digits[10];
        size_t n = 0;
        do {
            digits[n++] = static_cast<char>('0' + v % 10u);
            v /= 10u;
        } while (v != 0);
        while (n > 0) push(digits[--n]);
        return *this;
    }

    const char* c_str() const noexcept { return buf_; }
    size_t      size()  const noexcept { return len_; }
    bool        ok()    const noexcept { return ok_; }

private:
    void push(char c) noexcept
    {
        if (cap_ == 0 || len_ + 1 >= cap_) {
            ok_ = false;
            return;
        }
        buf_[len_++] = c;
        buf_[len_]   = '\0';
    }

    char*  buf_;
    size_t cap_;
    size_t len_ = 0;
    bool   ok_  = true;
};

} // namespace applet_util

#endif // APPLET_UTIL_H
