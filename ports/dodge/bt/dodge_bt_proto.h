/*
 * dodge_bt_proto.h: IPC handshake between OpenHarmony's libbt_vendor.z.so
 * (running inside blue_host) and dodge-btd (running inside the Android chroot).
 *
 * After the 16-byte request / 4-byte response handshake succeeds, the same
 * Unix SOCK_STREAM connection carries standard Bluetooth H4 packets in both
 * directions (type byte 0x01=CMD, 0x02=ACL, 0x03=SCO, 0x04=EVT, 0x05=ISO).
 */
#ifndef DODGE_BT_PROTO_H
#define DODGE_BT_PROTO_H

#include <stdint.h>

#define DODGE_BT_SOCK_PATH "/dev/dodge_bt.sock"
#define DODGE_BT_MAGIC     0x44425431u /* "DBT1" */

struct dodge_bt_open_req {
    uint32_t magic;
    uint8_t  has_bdaddr;
    uint8_t  bdaddr[6];  /* display order: bdaddr[0] = MSB/OUI, bdaddr[5] = LSB */
    uint8_t  reserved[5];
};

struct dodge_bt_open_rsp {
    int32_t  status;     /* 0 on success, negative errno on failure */
};

#endif /* DODGE_BT_PROTO_H */
