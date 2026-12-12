#include "mqtt/mqtt_frame.h"

#include "mqtt/mqtt_codec.h"

void MqttFrameReader::reset() noexcept
{
    filled_    = 0;
    parsed_    = 0;
    head_      = 0;
    total_     = 0;
    remaining_ = 0;
    value_     = 0;
    vbi_bytes_ = 0;
    have_len_  = false;
}

size_t MqttFrameReader::need() const noexcept
{
    // Header bytes come one at a time, so a read can never overshoot the packet.
    if (!have_len_) return 1;
    return total_ - filled_;
}

MqttFrameReader::Event MqttFrameReader::advance(size_t n, Mqtt5Reason& err) noexcept
{
    filled_ += n;

    while (!have_len_ && parsed_ < filled_) {
        if (parsed_ == 0) {                       // fixed header: type and flags
            ++parsed_;
            continue;
        }
        const uint8_t b = buf_[parsed_++];
        if (vbi_bytes_ == 4) {                    // a fifth continuation byte is never valid
            err = Mqtt5Reason::MalformedPacket;
            return Event::Error;
        }
        value_ += static_cast<uint32_t>(b & 0x7Fu) << (7u * vbi_bytes_);
        ++vbi_bytes_;

        if ((b & 0x80u) == 0) {                   // Remaining Length complete
            have_len_ = true;
            if (MqttCodec::vbi_size(value_) != vbi_bytes_) {   // not the minimal encoding
                err = Mqtt5Reason::MalformedPacket;
                return Event::Error;
            }
            head_      = 1u + vbi_bytes_;
            remaining_ = value_;
            total_     = head_ + remaining_;
            if (total_ > cap_) {                  // above our Maximum Packet Size
                err = Mqtt5Reason::PacketTooLarge;
                return Event::Error;
            }
        }
    }

    if (have_len_ && filled_ >= total_) return Event::Packet;
    return Event::NeedMore;
}
