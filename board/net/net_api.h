#pragma once

// Boundary between panda (unity build) and the lwIP side (separately
// compiled objects). Only plain C types cross this line: panda never sees
// lwIP types and lwIP never touches Ethernet hardware.

#include <stdbool.h>
#include <stdint.h>

#define ETH_MAC_LEN 6U
#define ETH_FRAME_MAX_LEN 1522U  // 1518 byte frame + 802.1Q tag, no FCS
#define ETH_SERIAL_LEN 24U  // 96-bit MCU unique ID in hex, as panda's USB serial

// Where panda's IPv4 address comes from
#define NET_ADDRESS_NONE 0U  // no address yet: getting one takes several seconds
#define NET_ADDRESS_LINK_LOCAL 1U  // 169.254.x.x, picked by panda as no DHCP server answered
#define NET_ADDRESS_DHCP 2U

// Ethernet status for the host (request 0xb9, debug builds only), which decides from
// it what is connected. Hosts have their own copy of this layout, so only ever append
// to it. IP addresses are in network byte order: ip[0] is the first number.
typedef struct __attribute__((packed)) {
  uint8_t link_up;
  uint8_t speed_mbps;  // 10 or 100
  uint8_t full_duplex;
  uint8_t hw_ready;  // 0 if the PHY or MAC does not start, which rules out a link
  uint8_t doip_enabled;  // activation line (request 0xb6): cars can keep Ethernet off without it
  uint8_t address_source;  // NET_ADDRESS_*
  uint8_t peer_mac[ETH_MAC_LEN];  // first sender since the link came up, 0 if none so far
  uint8_t ip[4];
  uint8_t netmask[4];
  uint8_t dhcp_server[4];  // 0 if there is none or it is not known
  // Totals since boot. Everything about the link and the addresses is 0 while it is down.
  uint32_t link_changes;
  uint32_t rx_frames;
  uint32_t rx_errors;  // damaged or oversized frames, not included in rx_frames
  uint32_t tx_frames;
} net_status_t;

// ***** Implemented by panda (board/drivers/eth.h) *****

// Reset and configure the PHY and MAC. Busy-waits ~40 ms for PHY power-up.
void eth_init(void);

// Link supervision, init retries and DMA error recovery. Main loop only.
void eth_service(void);

// True while the PHY reports link and the MAC/DMA are running.
bool eth_is_link_up(void);

// Fill in what the driver knows: the link, hardware and activation line fields and
// the totals. Main loop only. Debug builds only.
void eth_get_link_status(net_status_t *status);

// MAC address derived from the MCU unique ID (locally administered, unicast).
void eth_copy_mac(uint8_t mac[ETH_MAC_LEN]);

// Received frame without FCS, or NULL when none is pending. The frame stays
// valid until eth_rx_frame_release(), which must be called for every frame.
const uint8_t *eth_rx_frame_get(uint16_t *len);
void eth_rx_frame_release(void);

// DMA transmit buffer of ETH_FRAME_MAX_LEN bytes, or NULL while the TX ring is
// full. Fill it, then hand it to the DMA with eth_tx_frame_send().
uint8_t *eth_tx_buffer_get(void);
bool eth_tx_frame_send(uint16_t len);

// ***** Implemented by panda (board/net/net_platform.h) *****

// lwIP's millisecond clock, derived from the microsecond timer.
uint32_t sys_now(void);

// Panda serial (MCU unique ID as ETH_SERIAL_LEN hex characters) plus a NUL.
void net_get_serial(char serial[ETH_SERIAL_LEN + 1U]);

// ***** Implemented by the lwIP side (board/net/net.c) *****

// Bring up Ethernet, lwIP, the network interface, DHCP/AutoIP and IPv6 SLAAC.
// That is all the traffic panda starts by itself: no TCP connection is opened or
// listened for unless the host asks for one.
void net_init(void);

// Service Ethernet, then process received frames, link changes, lwIP timers and
// a pending net_vin_trigger(). Main loop only.
void net_poll(void);

// Copy the status as of the last net_poll(). Safe to call from interrupts. Debug
// builds only.
void net_get_status(net_status_t *status);

// ***** Implemented by the lwIP side (board/net/net_vin.c), debug builds only *****

#define NET_VIN_LEN 17U

// Status of the last VIN request, as sent to the host
#define NET_VIN_IDLE 0U  // none since boot
#define NET_VIN_PENDING 1U  // requested or in progress, for up to about 5 s
#define NET_VIN_OK 2U
#define NET_VIN_NO_LEASE 3U  // not on a Rivian's network, nothing was sent
#define NET_VIN_FAILED 4U  // no response, or no VIN in it

// Ask a Rivian for its VIN with a single HTTP request, made by net_poll(). No
// effect while one is pending. Safe to call from interrupts.
void net_vin_trigger(void);

// Write the status, followed by the VIN if it is NET_VIN_OK. Returns the length.
// Safe to call from interrupts.
uint32_t net_vin_get_result(uint8_t resp[1U + NET_VIN_LEN]);
