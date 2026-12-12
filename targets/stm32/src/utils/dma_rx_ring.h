#ifndef DMA_RX_RING_H
#define DMA_RX_RING_H

#include <cstdint>

/**
 * @brief Circular receive buffer fed directly by a DMA stream.
 *
 * The USART's DMA stream writes bytes into buffer() on its own and wraps at
 * kCapacity. A burst-end interrupt (USART IDLE) calls sync() with the stream's
 * remaining count; the producer index moves by the number of bytes the
 * controller wrote since the previous sync. pop() drains from the consumer side.
 *
 * Each index has a single writer, the capacity is a power of two, so the
 * unsigned difference head - tail is the occupancy and needs no critical
 * section. If the consumer falls more than one buffer behind, DMA overwrites
 * unread bytes; pop() detects the overlap, resynchronises the tail and counts
 * the lost bytes in dropped(). Nothing is allocated at runtime.
 *
 * The consumer side - pop(), used(), empty(), reset() - is the same shape as
 * RxRing; only the producer differs.
 *
 * The ring storage is supplied by the caller: the owning object may sit in
 * CCM RAM, which the DMA controller cannot reach, so the buffer must be
 * placed in ordinary SRAM separately.
 */
class DmaRxRing {
public:
    static constexpr uint16_t kCapacity = 8192;  ///< Ring size; must be a power of two.

    /** @brief Use @p storage (kCapacity bytes, DMA-reachable) as the ring. */
    explicit DmaRxRing(volatile uint8_t* storage) noexcept : buf_(storage) {}

    /** @brief Start of the contiguous DMA destination. */
    volatile uint8_t* buffer() { return buf_; }

    /** @brief Buffer length the DMA stream must be programmed with. */
    constexpr uint16_t capacity() const { return kCapacity; }

    /** @brief Discard every buffered byte; call with the DMA stream stopped. */
    void reset()
    {
        head_    = 0;
        tail_    = 0;
        pos_     = 0;
        dropped_ = 0;
    }

    /**
     * @brief Advance the producer index after DMA transferred more bytes.
     *
     * @param[in] remaining  Stream NDTR after the transfer.
     * @param[in] full_lap   true when the stream's transfer-complete flag is set.
     */
    void sync(uint16_t remaining, bool full_lap)
    {
        const uint16_t pos   = static_cast<uint16_t>((kCapacity - remaining) & kMask);
        uint32_t       delta = (static_cast<uint32_t>(pos) + kCapacity - pos_) & kMask;

        // A zero delta normally means "nothing new". With the full-lap flag it
        // means the controller wrote exactly one buffer between the two syncs.
        if (delta == 0 && full_lap)
            delta = kCapacity;

        head_ += delta;
        pos_   = pos;
    }

    /**
     * @brief Pop the oldest buffered byte.
     * @param[out] out Receives the byte when the ring was non-empty.
     * @return true when a byte was returned.
     */
    bool pop(char& out)
    {
        const uint32_t head = head_;
        if (head - tail_ > kCapacity) {
            dropped_ += (head - tail_) - kCapacity;
            tail_ = head - kCapacity;
        }
        if (head == tail_)
            return false;

        out = static_cast<char>(buf_[tail_ & kMask]);
        ++tail_;
        return true;
    }

    /** @brief Bytes the consumer may read, capped at one buffer. */
    uint16_t used() const
    {
        const uint32_t n = head_ - tail_;
        return static_cast<uint16_t>(n > kCapacity ? kCapacity : n);
    }

    /** @brief true when nothing is buffered. */
    bool empty() const { return head_ == tail_; }

    /** @brief Bytes overwritten by DMA before the consumer read them. */
    uint32_t dropped() const { return dropped_; }

private:
    static constexpr uint16_t kMask = kCapacity - 1;

    volatile uint8_t* const buf_;
    volatile uint32_t head_ = 0;   // written by the burst-end ISR, read by the consumer
    volatile uint32_t tail_ = 0;   // written by the consumer, read by the producer side
    uint16_t          pos_  = 0;   // last reported buffer position, producer side only
    uint32_t          dropped_ = 0;
};

#endif
