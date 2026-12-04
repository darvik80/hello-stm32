#ifndef KERNEL_NET_BYTE_STREAM_H
#define KERNEL_NET_BYTE_STREAM_H

/**
 * @file net_byte_stream.h
 * @brief ByteStream adapter over KernelNetApi for blocking clients (CoAP / DTLS / MQTT).
 *
 * Bridges the event-driven KernelNetApi (`on_recv` / `on_close`) to the synchronous
 * `ByteStream` interface until CoAP/MQTT/IoT are migrated into event-driven applets.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <scmRTOS.h>

#include "byte_stream.h"
#include "kernel/kernel_api.h"
#include "stm32f4xx.h"

namespace kernel {

class NetByteStream final : public ByteStream {
public:
    static constexpr uint8_t  kMaxPackets = 6;
    static constexpr uint16_t kMaxPktLen  = 1152;

    NetByteStream(const KernelApi* api, KernelSockProto proto) noexcept
        : api_(api), proto_(proto)
    {
    }

    bool open(etl::string_view host, uint16_t port, uint32_t) override
    {
        close();
        if (!api_ || !api_->net || !api_->net->connect) return false;
        char h[64];
        const size_t n = host.size() < sizeof(h) - 1 ? host.size() : sizeof(h) - 1;
        std::memcpy(h, host.data(), n);
        h[n] = '\0';

        KernelNetCallbacks cb{};
        cb.on_recv  = &NetByteStream::s_on_recv;
        cb.on_close = &NetByteStream::s_on_close;
        sock_ = api_->net->connect(proto_, h, port, &cb, this);
        if (sock_ == KERNEL_INVALID_SOCKET) return false;
        remote_closed_ = false;
        return true;
    }

    bool write(const uint8_t* head, size_t head_len,
               const uint8_t* tail, size_t tail_len) override
    {
        if (sock_ == KERNEL_INVALID_SOCKET || remote_closed_ || !api_ || !api_->net) return false;
        if (tail_len == 0) {
            return head_len == 0 ||
                   api_->net->send(sock_, head, static_cast<uint32_t>(head_len)) ==
                       static_cast<int32_t>(head_len);
        }
        if (proto_ == KERNEL_PROTO_UDP) {
            // UDP must transmit head + tail as a single datagram.
            const size_t total = head_len + tail_len;
            if (total > kMaxPktLen) return false;
            if (head_len) std::memcpy(tx_tmp_, head, head_len);
            std::memcpy(tx_tmp_ + head_len, tail, tail_len);
            return api_->net->send(sock_, tx_tmp_, static_cast<uint32_t>(total)) ==
                   static_cast<int32_t>(total);
        }
        if (head_len > 0 &&
            api_->net->send(sock_, head, static_cast<uint32_t>(head_len)) !=
                static_cast<int32_t>(head_len)) {
            return false;
        }
        return api_->net->send(sock_, tail, static_cast<uint32_t>(tail_len)) ==
               static_cast<int32_t>(tail_len);
    }

    int read(uint8_t* dst, size_t cap, uint32_t timeout_ms) override
    {
        const uint32_t start = static_cast<uint32_t>(OS::get_tick_count());
        for (;;) {
            {
                const uint32_t pm = __get_PRIMASK();
                __disable_irq();
                if (count_ > 0) {
                    Packet& p = pkts_[head_];
                    const size_t avail = p.len - p.pos;
                    const size_t take  = avail < cap ? avail : cap;
                    std::memcpy(dst, p.data + p.pos, take);
                    if (proto_ == KERNEL_PROTO_UDP || p.pos + take >= p.len) {
                        head_ = static_cast<uint8_t>((head_ + 1u) % kMaxPackets);
                        --count_;
                    } else {
                        p.pos += static_cast<uint16_t>(take);
                    }
                    __set_PRIMASK(pm);
                    return static_cast<int>(take);
                }
                const bool closed = (sock_ == KERNEL_INVALID_SOCKET || remote_closed_);
                __set_PRIMASK(pm);
                if (closed) return -1;
            }

            const uint32_t elapsed = static_cast<uint32_t>(OS::get_tick_count()) - start;
            if (elapsed >= timeout_ms) return 0;
            const uint32_t rem = timeout_ms - elapsed;
            rx_ev_.wait(static_cast<timeout_t>(rem > 20u ? 20u : rem));
        }
    }

    void close() override
    {
        if (sock_ != KERNEL_INVALID_SOCKET && api_ && api_->net && api_->net->close) {
            api_->net->close(sock_);
            sock_ = KERNEL_INVALID_SOCKET;
        }
        const uint32_t pm = __get_PRIMASK();
        __disable_irq();
        head_ = tail_ = count_ = 0;
        remote_closed_ = true;
        __set_PRIMASK(pm);
    }

    bool connected() const
    {
        return sock_ != KERNEL_INVALID_SOCKET && !remote_closed_;
    }

private:
    struct Packet {
        uint16_t len = 0;
        uint16_t pos = 0;
        uint8_t  data[kMaxPktLen]{};
    };

    static void s_on_recv(KernelSocket, const uint8_t* data, uint32_t len, void* ctx)
    {
        auto* s = static_cast<NetByteStream*>(ctx);
        const uint32_t pm = __get_PRIMASK();
        __disable_irq();
        if (s->count_ < kMaxPackets) {
            Packet& p = s->pkts_[s->tail_];
            const uint16_t n = (len < kMaxPktLen) ? static_cast<uint16_t>(len) : kMaxPktLen;
            std::memcpy(p.data, data, n);
            p.len = n;
            p.pos = 0;
            s->tail_ = static_cast<uint8_t>((s->tail_ + 1u) % kMaxPackets);
            ++s->count_;
        }
        __set_PRIMASK(pm);
        s->rx_ev_.signal();
    }

    static void s_on_close(KernelSocket, int, void* ctx)
    {
        auto* s = static_cast<NetByteStream*>(ctx);
        s->remote_closed_ = true;
        s->sock_          = KERNEL_INVALID_SOCKET;
        s->rx_ev_.signal();
    }

    const KernelApi*    api_;
    KernelSockProto     proto_;
    KernelSocket        sock_          = KERNEL_INVALID_SOCKET;
    volatile bool       remote_closed_ = true;
    OS::TEventFlag      rx_ev_;
    Packet              pkts_[kMaxPackets]{};
    uint8_t             tx_tmp_[kMaxPktLen]{};
    volatile uint8_t    head_  = 0;
    volatile uint8_t    tail_  = 0;
    volatile uint8_t    count_ = 0;
};

} // namespace kernel

#endif
