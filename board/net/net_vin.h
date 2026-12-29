#pragma once

#include "lwip/netif.h"

// Carry out net_vin_trigger() (net_api.h): read the VIN from the HTTP API of the
// Rivian that gave netif its address, and print it. Does nothing unless asked.
// Call from the main loop. Only built into debug (ALLOW_DEBUG) firmware.
void net_vin_poll(const struct netif *netif);
