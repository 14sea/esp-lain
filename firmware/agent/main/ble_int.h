/* Between ble.c (the Bluetooth stack and the console service) and peer.c (the data link between two boards). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "host/ble_hs.h"

/* ble.c */
void ble_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));     /* one line for the USB console */
void ble_advertise(void);       /* starts the advertising again, with what is wanted now */
uint8_t ble_own_addr_type(void);
bool ble_synced(void);
bool ble_pair_locked(void);     /* too many failed pairings; /ble pair opens the lock */
/* Deletes the keys of a pairing without a code, if this connection is the result of one. Call it when the
 * encryption of a connection ended and the connection is not accepted. */
void ble_drop_weak_keys(uint16_t conn);
void ble_pair_result(bool ok);

/* peer.c */
extern const struct ble_gatt_svc_def peer_svcs[];
extern const ble_uuid128_t peer_svc_uuid;
void peer_init(void);
/* A connection came in. true = it belongs to the peer link (peer.c keeps it or closes it). */
bool peer_claim(uint16_t conn);
/* An event of a connection that came in. true = it was the connection of the peer link; *rc is the result. */
bool peer_listener_event(struct ble_gap_event *ev, int *rc);
bool peer_is_addr(const ble_addr_t *id_addr);   /* is this the board of the peer link? */
int peer_wants_adv(void);       /* 0 = no; 1 = yes; 2 = yes, and the advertising must show the peer service */
void peer_tick(void);           /* each second, in the task of the Bluetooth stack */
void peer_bonds_cleared(void);  /* all pairing keys were deleted */
