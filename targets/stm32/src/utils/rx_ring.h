#ifndef RX_RING_H
#define RX_RING_H

#include <cstdint>

/**
 * @brief Fixed-capacity single-producer / single-consumer byte ring.
 *
 * The producer is the USART receive interrupt, the consumer the process draining
 * the link, so a burst is buffered instead of overrun while the consumer sleeps.
 * One writer per index plus a power-of-two capacity make the unsigned difference
 * head - tail the only occupancy test, which needs no critical section; the
 * storage is a member array, so nothing is allocated at runtime.
 *
 * The consumer side - pop(), used(), empty(), reset() - is the same shape as
 * DmaRxRing; only the producer differs.
 */
class RxRing {
public:
    static constexpr uint16_t kCapacity = 1024;  ///< Ring size; must be a power of two.

    /** @brief Discard every buffered byte. Safe from either side. */
    void reset()
    {
        head_ = 0;
        tail_ = 0;
    }

    /**
     * @brief Append one byte.
     * @param[in] b Byte to store.
     * @return true when stored, false when the ring is full and @p b was dropped.
     */
    bool push(uint8_t b)
    {
        if (head_ - tail_ >= kCapacity)
            return false;
        buf_[head_ & kMask] = b;
        ++head_;
        return true;
    }

    /**
     * @brief Pop the oldest buffered byte.
     * @param[out] out Receives the byte when the ring was non-empty.
     * @return true when a byte was returned.
     */
    bool pop(char& out)
    {
        if (head_ == tail_)
            return false;
        out = static_cast<char>(buf_[tail_ & kMask]);
        ++tail_;
        return true;
    }

    /** @brief Bytes currently buffered. */
    uint16_t used() const { return static_cast<uint16_t>(head_ - tail_); }

    /** @brief true when nothing is buffered. */
    bool empty() const { return head_ == tail_; }

private:
    static constexpr uint32_t kMask = kCapacity - 1;

    volatile uint8_t  buf_[kCapacity];
    volatile uint32_t head_ = 0;   // written by the producer, read by the consumer
    volatile uint32_t tail_ = 0;   // written by the consumer, read by the producer
};

#endif
