#ifndef MQTT_MQTT_FRAME_H
#define MQTT_MQTT_FRAME_H

#include <cstddef>
#include <cstdint>

#include "etl/span.h"
#include "mqtt/mqtt_types.h"

/**
 * @brief Splits an MQTT byte stream into packets without copying them.
 *
 * The reader owns no storage; it works inside the buffer the client passes in
 * (kMqttRxPacketMax bytes). The packet lands in that buffer exactly as it arrives:
 * the fixed header, the Variable Byte Integer and the body, in place.
 *
 * Reads are sized so they never run past the end of the current packet: while the
 * header is incomplete need() is 1, and once the length is known it is the rest of
 * the packet. Bytes of the next packet therefore stay in the stream, untouched.
 *
 * Usage:
 *   const size_t n = stream.read(r.dst(), r.need(), timeout);
 *   switch (r.advance(n, err)) { case Packet: dispatch(r); r.reset(); ... }
 */
class MqttFrameReader {
public:
    enum class Event : uint8_t {
        NeedMore,   ///< More bytes are needed; read need() bytes into dst().
        Packet,     ///< A whole packet is in the buffer; see type(), flags(), body().
        Error,      ///< The stream is not valid MQTT; the reason is in the out-parameter.
    };

    constexpr MqttFrameReader() noexcept = default;
    constexpr MqttFrameReader(uint8_t* buf, size_t cap) noexcept : buf_(buf), cap_(cap) {}

    /** @brief Start the next packet. */
    void reset() noexcept;

    /** @brief Bytes to ask the stream for next (never more than the packet still needs). */
    size_t need() const noexcept;

    /** @brief Where the next bytes go. */
    uint8_t* dst() noexcept { return buf_ + filled_; }

    /**
     * @brief Account for @p n bytes the stream stored at dst().
     * @param[out] err  Reason to send back on Error (MalformedPacket or PacketTooLarge).
     */
    Event advance(size_t n, Mqtt5Reason& err) noexcept;

    /** @brief Packet type nibble of the completed packet. */
    MqttPacketType type() const noexcept { return static_cast<MqttPacketType>(buf_[0] >> 4); }

    /** @brief Flag nibble of the completed packet. */
    uint8_t flags() const noexcept { return buf_[0] & 0x0Fu; }

    /** @brief Body of the completed packet: everything after Remaining Length. */
    etl::span<const uint8_t> body() const noexcept { return {buf_ + head_, remaining_}; }

private:
    uint8_t* buf_       = nullptr;
    size_t   cap_       = 0;
    size_t   filled_    = 0;    ///< Bytes stored so far.
    size_t   parsed_    = 0;    ///< Header bytes already examined.
    size_t   head_      = 0;    ///< Fixed header length, known once the length is decoded.
    size_t   total_     = 0;    ///< Whole packet length, known once the length is decoded.
    uint32_t remaining_ = 0;    ///< Remaining Length.
    uint32_t value_     = 0;    ///< Length being decoded.
    uint8_t  vbi_bytes_ = 0;    ///< Bytes of the Remaining Length consumed so far.
    bool     have_len_  = false;
};

#endif // MQTT_MQTT_FRAME_H
