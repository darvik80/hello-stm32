#ifndef APPLET_APPLET_ARENA_H
#define APPLET_APPLET_ARENA_H

/**
 * @file applet_arena.h
 * @brief First-fit allocator for the blocks applet images run from. Header-only.
 *
 * The core owns applet RAM as one region (the linker's APPLET_RAM). Each loaded applet
 * takes one block; a block is returned when its applet stops. Blocks are 8-byte aligned.
 * Nothing here touches memory: the caller copies the image into the block it gets.
 */

#include <cstdint>

namespace applet {

class Arena {
public:
    /** @brief Most blocks at once: one per running applet, with room to spare. */
    static constexpr uint8_t kMaxBlocks = 8;

    Arena() noexcept = default;

    /** @brief Manage the region [base, base+size). Forgets all blocks. */
    void init(uintptr_t base, uint32_t size) noexcept
    {
        base_  = base;
        size_  = size;
        count_ = 0;
    }

    /**
     * @brief Take a block of @p size bytes (rounded up to 8).
     * @return Its address, or 0 when no free gap is large enough.
     */
    uintptr_t alloc(uint32_t size) noexcept
    {
        if (size == 0 || size > size_) return 0;
        const uint32_t need = align8(size);
        if (need > size_ || count_ >= kMaxBlocks) return 0;

        uint32_t off = 0;
        for (uint8_t i = 0; i < count_; ++i) {
            if (blocks_[i].off - off >= need) return insert(i, off, need);
            off = blocks_[i].off + blocks_[i].size;
        }
        if (size_ - off >= need) return insert(count_, off, need);
        return 0;
    }

    /** @brief Return the block at @p addr. Unknown addresses (and 0) are ignored. */
    void release(uintptr_t addr) noexcept
    {
        if (addr < base_) return;
        const uint32_t off = static_cast<uint32_t>(addr - base_);
        for (uint8_t i = 0; i < count_; ++i) {
            if (blocks_[i].off != off) continue;
            for (uint8_t k = i; k + 1 < count_; ++k) blocks_[k] = blocks_[k + 1];
            --count_;
            return;
        }
    }

    uintptr_t base()     const noexcept { return base_; }
    uint32_t  capacity() const noexcept { return size_; }
    uint8_t   blocks()   const noexcept { return count_; }

    /** @brief Bytes held by blocks. */
    uint32_t used() const noexcept
    {
        uint32_t sum = 0;
        for (uint8_t i = 0; i < count_; ++i) sum += blocks_[i].size;
        return sum;
    }

private:
    struct Block {
        uint32_t off;    ///< Offset from base_.
        uint32_t size;   ///< Bytes, multiple of 8.
    };

    static uint32_t align8(uint32_t n) noexcept { return (n + 7u) & ~7u; }

    uintptr_t insert(uint8_t at, uint32_t off, uint32_t size) noexcept
    {
        for (uint8_t k = count_; k > at; --k) blocks_[k] = blocks_[k - 1];
        blocks_[at] = Block{off, size};
        ++count_;
        return base_ + off;
    }

    uintptr_t base_  = 0;
    uint32_t  size_  = 0;
    Block     blocks_[kMaxBlocks] = {};   ///< Sorted by offset.
    uint8_t   count_ = 0;
};

} // namespace applet

#endif // APPLET_APPLET_ARENA_H
