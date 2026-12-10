/* The conversation over Bluetooth LE: a second way in for the same console that the USB port gives. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

void ble_init(void);                    /* starts the Bluetooth stack and the advertising. Needs nvs_flash_init() first. */
void ble_enable(bool on);               /* off: stops the advertising and closes the connection */
bool ble_ready(void);                   /* a paired device is connected and listens */
/* Output for the connected device. Does nothing when ble_ready() is false. Waits at most about 2 seconds if the
 * link is slow, then drops data. One caller at a time. */
void ble_write(const char *p, size_t n);
size_t ble_read(char *buf, size_t cap); /* bytes that the connected device sent; does not wait */
/* One line about something that happened (a pairing code, a connection). Returns false if there is none.
 * These lines are for the USB console only: a pairing code must not go out over the radio. */
bool ble_event(char *buf, size_t cap);
void ble_info(char *buf, size_t cap);   /* "ble=up ble_itvl=50 bonds=1 ..." for the status line */
int ble_forget(void);                   /* deletes all pairings and closes the connection; returns how many there were */
void ble_allow_pairing(void);           /* after too many failed pairings, new ones are refused until this call */

/* peer.c: the data link between two esp-lain boards */
void peer_command(int argc, char **argv, bool from_ble, char *reply, size_t rcap);     /* "/peer ..." without the first word */
void peer_info(char *buf, size_t cap);  /* "peer=up" for the status line */
