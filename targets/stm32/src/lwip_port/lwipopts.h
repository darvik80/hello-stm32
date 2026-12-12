#ifndef LWIP_PORT_LWIPOPTS_H
#define LWIP_PORT_LWIPOPTS_H

/**
 * @file lwipopts.h
 * @brief lwIP 2.2 configuration for the cooperative STM32F407 microkernel.
 *
 * NO_SYS=1: the stack runs on a single owner thread with the raw API, so there is
 * no tcpip thread, no sys_arch mailbox and no socket/netconn layer. Pools are
 * static; allocation is never used. The Ethernet netif is a link-down stub and
 * the Wi-Fi netif receives 802.3 frames from the ESP32-C3 over the netlink UART.
 */

#define NO_SYS                      1
#define SYS_LIGHTWEIGHT_PROT        0
#define LWIP_TIMERS                 1
#define LWIP_TIMERS_CUSTOM          0
#define LWIP_EVENT_API              0
#define LWIP_CALLBACK_API           1

#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define LWIP_COMPAT_SOCKETS         0
#define LWIP_ALTCP                  0
#define LWIP_NETIF_API              0
#define LWIP_NETIF_LOOPBACK         0
#define LWIP_HAVE_LOOPIF            0

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_RAW                    0
#define LWIP_DHCP                   1
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_DNS                    1
#define LWIP_IGMP                   0
#define LWIP_AUTOIP                 0
#define LWIP_ACD                    0
#define IP_REASSEMBLY               0
#define IP_FRAG                     0
#define LWIP_MULTICAST_PING         1
#define LWIP_BROADCAST_PING         1

#define LWIP_NETIF_TX_SINGLE_PBUF   1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define ETH_PAD_SIZE                0
#define ARP_TABLE_SIZE              8
#define ARP_QUEUEING                1

#define DHCP_DOES_ARP_CHECK         0
#define DNS_TABLE_SIZE              4
#define DNS_MAX_NAME_LENGTH         128
#define DNS_MAX_SERVERS             2

#define TCP_MSS                     1460
#define TCP_WND                     (2 * TCP_MSS)
#define TCP_SND_BUF                 (2 * TCP_MSS)
#define TCP_SND_QUEUELEN            8
#define TCP_OVERSIZE                TCP_MSS
#define TCP_LISTEN_BACKLOG          1
#define TCP_DEFAULT_LISTEN_BACKLOG  2
#define TCP_KEEPIDLE_DEFAULT        60000UL
#define TCP_KEEPINTVL_DEFAULT       15000UL
#define TCP_KEEPCNT_DEFAULT         4U
#define MEMP_NUM_TCP_PCB            12
#define MEMP_NUM_TCP_PCB_LISTEN     2
#define MEMP_NUM_TCP_SEG            16

#define MEMP_NUM_UDP_PCB            6
#define MEMP_NUM_ARP_QUEUE          8
#define MEMP_NUM_NETBUF             0
#define MEMP_NUM_NETCONN            0

#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (12 * 1024)
#define MEMP_MEM_MALLOC             0
#define MEMP_OVERFLOW_CHECK         0
#define PBUF_POOL_SIZE              8
#define PBUF_POOL_BUFSIZE           1540
#define PBUF_LINK_HLEN              14
#define PBUF_LINK_ENCAPSULATION_HLEN 0

#define LWIP_STATS                  0
#define LWIP_DEBUG                  0
#define LWIP_NOASSERT               0

/** @brief Hardware RNG and panic helpers are declared in arch/cc.h. */
#define LWIP_RAND()                 lwip_port_rand()
#define LWIP_PLATFORM_ASSERT(x)     lwip_port_panic(x)
#define LWIP_PLATFORM_DIAG(x)       do { } while (0)

#endif
