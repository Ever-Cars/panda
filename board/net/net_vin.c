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
#define NET_VIN_LEN 17U
#define NET_VIN_RESPONSE_SIZE 512U  // headers and body are about 230 bytes
#define NET_VIN_TIMEOUT_TICKS 10U  // 5 s, in tcp_poll()'s 500 ms units

// Keep trying for a minute: the API may come up later than the DHCP server
#define NET_VIN_ATTEMPTS 12U
#define NET_VIN_RETRY_MS 5000U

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
static uint32_t net_vin_attempts;  // left for this lease, 0 once the VIN was read
static uint32_t net_vin_next_ms;  // earliest start of the next attempt
static char net_vin_response[NET_VIN_RESPONSE_SIZE];
static uint16_t net_vin_response_len;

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
    net_vin_attempts = 0U;
    print("NET VIN: "); print(vin); print("\n");
  } else {
    print("NET VIN: "); print(failure); print((net_vin_attempts > 0U) ? ", retrying\n" : ", giving up\n");
    if (net_vin_response_len > 0U) {
      print(net_vin_response); print("\n");
    }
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
  }
}

void net_vin_poll(const struct netif *netif) {
  uint32_t now = sys_now();

  // A lease on the API's subnet is what identifies a Rivian. Nothing is sent on
  // any other network.
  bool on_rivian = netif_is_link_up(netif) && (dhcp_supplied_address(netif) != 0U) &&
                   ip4_addr_net_eq(ip_2_ip4(&net_vin_server), netif_ip4_addr(netif), netif_ip4_netmask(netif));

  if (!on_rivian) {
    // Start over with the next lease, which may be another vehicle's. A request
    // cut off by an unplug just times out.
    net_vin_attempts = NET_VIN_ATTEMPTS;
    net_vin_next_ms = now;
  } else if ((net_vin_pcb == NULL) && (net_vin_attempts > 0U) && ((int32_t)(now - net_vin_next_ms) >= 0)) {
    net_vin_attempts--;
    net_vin_next_ms = now + NET_VIN_RETRY_MS;
    net_vin_start();
  } else {
    // in progress, waiting to retry, or done
  }
}

#else

void net_vin_poll(const struct netif *netif) {
  (void)netif;
}

#endif
