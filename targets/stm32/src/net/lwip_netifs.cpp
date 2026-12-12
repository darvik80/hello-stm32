#include "net/lwip_netifs.h"

#include "lwip/etharp.h"
#include "lwip/pbuf.h"

namespace net {

namespace {

err_t eth_stub_linkoutput(struct netif*, struct pbuf*) noexcept
{
    return ERR_IF;
}

err_t wifi_linkoutput(struct netif* nif, struct pbuf* p) noexcept
{
    auto* wl = static_cast<WifiLink*>(nif->state);
    if (!wl || !wl->link || !wl->link->ready()) return ERR_IF;
    // LWIP_NETIF_TX_SINGLE_PBUF=1: p is one contiguous buffer.
    if (p->len != p->tot_len) return ERR_BUF;
    return wl->link->send_data(static_cast<const uint8_t*>(p->payload), p->len)
               ? ERR_OK : ERR_IF;
}

} // namespace

err_t eth_stub_init(struct netif* nif) noexcept
{
    nif->name[0] = 'e';
    nif->name[1] = 't';
    nif->name[2] = 'h';
    nif->output     = etharp_output;
    nif->linkoutput = eth_stub_linkoutput;
    nif->mtu        = 1500;
    nif->hwaddr_len = 6;
    nif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    return ERR_OK;
}

err_t wifi_netif_init(struct netif* nif) noexcept
{
    nif->name[0] = 'w';
    nif->name[1] = 'l';
    nif->name[2] = '0';
    nif->output     = etharp_output;
    nif->linkoutput = wifi_linkoutput;
    nif->mtu        = 1500;
    nif->hwaddr_len = 6;
    nif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    return ERR_OK;
}

err_t wifi_netif_input(struct netif* nif, const uint8_t* frame, uint32_t len) noexcept
{
    if (!nif || !frame || len == 0 || len > 1520) return ERR_BUF;
    struct pbuf* p = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(len), PBUF_POOL);
    if (!p) return ERR_MEM;
    if (pbuf_take(p, frame, static_cast<u16_t>(len)) != ERR_OK) {
        pbuf_free(p);
        return ERR_MEM;
    }
    if (nif->input(p, nif) != ERR_OK) {
        pbuf_free(p);
        return ERR_IF;
    }
    return ERR_OK;
}

} // namespace net
