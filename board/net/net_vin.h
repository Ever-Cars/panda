#pragma once

#include "lwip/netif.h"

// Once a Rivian's DHCP server has given netif an address, read the VIN from the
// vehicle's HTTP API and print it, once per lease. Call from the main loop.
// Only built into debug (ALLOW_DEBUG) firmware.
void net_vin_poll(const struct netif *netif);
