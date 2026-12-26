/* WiFi (credentials given at run time, kept in RAM only) and the TLS connection to the API */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "agent.h"

void net_init(void);
/* Set the network to join and start connecting. identity == NULL: normal password network; otherwise WPA2-Enterprise (eduroam) */
bool net_set_wifi(const char *ssid, const char *identity, const char *password);   /* false: refused, see net_last_error() */
bool net_copy_wifi(char *ssid, size_t scap, char *identity, size_t icap, char *password, size_t pcap, bool *eap);   /* for /save only */
void net_forget(void);                  /* disconnect and erase the credentials in RAM */
bool net_has_wifi(void);                /* credentials were already given */
bool net_up(void);                      /* an IP address was already obtained */
bool net_wait_up(int timeout_ms);
#define NET_IP_LEN 16
#define NET_ERR_LEN 48
/* These two copy the text into the buffer of the caller and return the buffer: the Wi-Fi events change the text in
 * a different task. */
const char *net_ip(char buf[NET_IP_LEN]);
int net_rssi(void);
const char *net_last_error(char buf[NET_ERR_LEN]);      /* reason of the last disconnect */
/* Scan and give the name of each network to fn (duplicates removed) */
int net_scan(void (*fn)(void *ud, const char *ssid, int rssi, bool enterprise), void *ud);

void net_transport(ag_Transport *t);    /* fill in the transport layer for esp_tls */
/* fn is called again and again while a read of the transport waits for data. It returns the milliseconds after which it
 * wants the next call (-1 = no wish). It runs in the task that reads. */
void net_set_idle(int (*fn)(void));
/* fn tells if the user wants to stop (not 0 = yes). A read or a write of the transport that waits then fails at
 * once (a read: within 1 second), and does not wait for its timeout. */
void net_set_stop(int (*fn)(void));
