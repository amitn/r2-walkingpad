// Finds a WalkingPad, connects to it and moves raw bytes. Knows nothing about what they mean.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAD_NAME_LEN 24
#define PAD_RX_MAX   64

typedef struct { uint8_t type, val[6]; } pad_addr_t;

typedef enum {
    PAD_BLE_READY,      // the Bluetooth stack is up; scanning can start
    PAD_BLE_FOUND,      // addr, name (empty if this advert did not carry it)
    PAD_BLE_UP,         // subscribed, ready to write
    PAD_BLE_DOWN,       // the connection, or the attempt, ended
    PAD_BLE_RX,         // data, len
} pad_ble_ev_t;

typedef struct {
    pad_ble_ev_t ev;
    pad_addr_t   addr;
    char         name[PAD_NAME_LEN];
    uint8_t      len;
    uint8_t      data[PAD_RX_MAX];
} pad_ble_msg_t;

// The callback runs on the Bluetooth task: copy the message and return.
typedef void (*pad_ble_cb_t)(const pad_ble_msg_t *msg);

void pad_ble_init(pad_ble_cb_t cb);
bool pad_ble_scan(void);                        // runs until connect or stop; repeats are harmless
void pad_ble_scan_stop(void);
bool pad_ble_connect(const pad_addr_t *addr);   // answered by PAD_BLE_UP or PAD_BLE_DOWN if true
void pad_ble_disconnect(void);                  // answered by PAD_BLE_DOWN if there was a link
void pad_ble_stop(void);                        // turns Bluetooth off until the next restart
bool pad_ble_write(const uint8_t *data, size_t len);
