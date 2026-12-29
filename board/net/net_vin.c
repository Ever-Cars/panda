#include <stdbool.h>

#include "lwip/def.h"
#include "lwip/dhcp.h"
#include "lwip/tcp.h"

#include "net_api.h"
#include "net_vin.h"

#ifdef ALLOW_DEBUG

// panda, board/drivers/uart.h
extern void print(const char *a);

#define NET_VIN_PORT 8000U
#define NET_VIN_RESPONSE_SIZE 512U  // headers and body are about 230 bytes
#define NET_VIN_TIMEOUT_TICKS 10U  // 5 s, in tcp_poll()'s 500 ms units

// The vehicle runs its DHCP server and its HTTP API on this address
static const ip_addr_t net_vin_server = IPADDR4_INIT_BYTES(172, 28, 2, 64);

// Asking the server to close marks the end of the response, so its length does
// not have to be parsed
static const char net_vin_request[] =
  "GET /api/v1/deployments/vin HTTP/1.1\r\n"
  "Host: 172.28.2.64:8000\r\n"
  "Connection: close\r\n"
  "\r\n";

static struct tcp_pcb *net_vin_pcb;  // NULL when no request is in progress
static char net_vin_response[NET_VIN_RESPONSE_SIZE];
static uint16_t net_vin_response_len;

// Shared with the USB and SPI interrupts, which only ever set NET_VIN_PENDING.
// The main loop makes the request, then replaces that with the outcome.
static volatile uint8_t net_vin_status;
static volatile char net_vin_result[NET_VIN_LEN];  // valid while the status is NET_VIN_OK

// lwIP can't be asked from an interrupt, so the main loop keeps the answer ready
static volatile uint8_t net_status;

// Find the VIN in the body, {"vin": "<17 characters>", "status": "Success"}, and
// terminate it in place. NULL if there is none.
static const char *net_vin_parse(void) {
  static const char key[] = "\"vin\"";
  const char *vin = NULL;

  char *s = lwip_strnstr(net_vin_response, key, net_vin_response_len);
  if (s != NULL) {
    s += sizeof(key) - 1U;
    while (lwip_isspace(*s) || (*s == ':')) {
      s++;
    }
    if (*s == '"') {
      s++;
      uint32_t len = 0U;
      while (lwip_isdigit(s[len]) || lwip_isupper(s[len])) {
        len++;
      }
      if ((len == NET_VIN_LEN) && (s[len] == '"')) {
        s[len] = '\0';
        vin = s;
      }
    }
  }
  return vin;
}

// Every request ends here, whatever its outcome. The pcb is no longer ours.
static void net_vin_finish(const char *failure) {
  net_vin_pcb = NULL;
  net_vin_response[net_vin_response_len] = '\0';

  const char *vin = net_vin_parse();
  if (vin != NULL) {
    print("NET VIN: "); print(vin); print("\n");
    for (uint32_t i = 0U; i < NET_VIN_LEN; i++) {
      net_vin_result[i] = vin[i];
    }
    net_vin_status = NET_VIN_OK;  // last, since it makes the result readable
  } else {
    print("NET VIN: "); print(failure); print("\n");
    if (net_vin_response_len > 0U) {
      print(net_vin_response); print("\n");
    }
    net_vin_status = NET_VIN_FAILED;
  }
}

// lwIP frees the pcb itself: refused, reset or aborted
static void net_vin_error(void *arg, err_t err) {
  (void)arg;
  net_vin_finish((err == ERR_RST) ? "connection refused or reset" : "no complete response");
}

static err_t net_vin_timeout(void *arg, struct tcp_pcb *pcb) {
  (void)arg;
  tcp_abort(pcb);  // calls net_vin_error()
  return ERR_ABRT;
}

static err_t net_vin_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
  (void)arg;
  (void)err;
  err_t ret = ERR_OK;

  if (p != NULL) {
    // Keep what fits and drop the rest
    uint16_t room = (NET_VIN_RESPONSE_SIZE - 1U) - net_vin_response_len;
    net_vin_response_len += pbuf_copy_partial(p, &net_vin_response[net_vin_response_len], room, 0U);
    tcp_recved(pcb, p->tot_len);
    (void)pbuf_free(p);
  } else {
    // The server closed the connection: the response is complete
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0U);
    if (tcp_close(pcb) != ERR_OK) {
      tcp_abort(pcb);
      ret = ERR_ABRT;
    }
    net_vin_finish("no VIN in response");
  }
  return ret;
}

static err_t net_vin_connected(void *arg, struct tcp_pcb *pcb, err_t err) {
  (void)arg;
  (void)err;
  // lwIP sends it after this returns. If it can't be queued, the request times out.
  return tcp_write(pcb, net_vin_request, sizeof(net_vin_request) - 1U, 0U);
}

static void net_vin_start(void) {
  net_vin_response_len = 0U;
  net_vin_pcb = tcp_new();
  if (net_vin_pcb != NULL) {
    tcp_recv(net_vin_pcb, net_vin_recv);
    tcp_err(net_vin_pcb, net_vin_error);
    tcp_poll(net_vin_pcb, net_vin_timeout, NET_VIN_TIMEOUT_TICKS);
    if (tcp_connect(net_vin_pcb, &net_vin_server, NET_VIN_PORT, net_vin_connected) != ERR_OK) {
      tcp_abort(net_vin_pcb);  // calls net_vin_error()
    }
  } else {
    net_vin_finish("out of TCP connections");
  }
}

void net_vin_trigger(void) {
  net_vin_status = NET_VIN_PENDING;
}

uint32_t net_vin_get_result(uint8_t resp[1U + NET_VIN_LEN]) {
  uint32_t len = 1U;
  resp[0] = net_vin_status;
  if (resp[0] == NET_VIN_OK) {
    for (uint32_t i = 0U; i < NET_VIN_LEN; i++) {
      resp[1U + i] = (uint8_t)net_vin_result[i];
    }
    len += NET_VIN_LEN;
  }
  return len;
}

uint8_t net_get_status(void) {
  return net_status;
}

static uint8_t net_check_status(const struct netif *netif) {
  uint8_t status = NET_STATUS_NO_ADDRESS;

  if (!netif_is_link_up(netif)) {
    status = NET_STATUS_LINK_DOWN;
  } else if (dhcp_supplied_address(netif) != 0U) {
    // A lease on the API's subnet is what identifies a Rivian
    bool rivian = ip4_addr_net_eq(ip_2_ip4(&net_vin_server), netif_ip4_addr(netif), netif_ip4_netmask(netif));
    status = rivian ? NET_STATUS_RIVIAN : NET_STATUS_OTHER_LEASE;
  } else if (ip4_addr_islinklocal(netif_ip4_addr(netif))) {
    status = NET_STATUS_LINK_LOCAL;
  } else {
    // none yet, or an old lease that is not confirmed since the cable was replugged
  }
  return status;
}

void net_vin_poll(const struct netif *netif) {
  net_status = net_check_status(netif);

  if ((net_vin_status == NET_VIN_PENDING) && (net_vin_pcb == NULL)) {
    // Nothing is sent on any other network, and the request does not wait for a
    // lease to come
    if (net_status == NET_STATUS_RIVIAN) {
      net_vin_start();
    } else {
      print("NET VIN: no lease from a Rivian\n");
      net_vin_status = NET_VIN_NO_LEASE;
    }
  }
}

#else

void net_vin_poll(const struct netif *netif) {
  (void)netif;
}

#endif
