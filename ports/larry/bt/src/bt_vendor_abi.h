/*
 * The interface between OpenHarmony's HCI host and libbt_vendor.z.so, as declared in
 * drivers/peripheral/bluetooth/hci/hdi_service/implement/ohos_bt_vendor_lib.h (OpenHarmony 7.0).
 * Restated here in C so that the library builds with the NDK alone; the layout must stay the same.
 */
#ifndef BT_VENDOR_ABI_H
#define BT_VENDOR_ABI_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    HCI_CMD,
    HCI_EVT,
    HCI_ACL_OUT,
    HCI_ACL_IN,
    HCI_MAX_CHANNEL
} hci_channels_t;

typedef enum {
    BTC_OP_RESULT_SUCCESS,
    BTC_OP_RESULT_FAIL,
} BtOpResultT;

typedef enum {
    BT_OP_POWER_ON,           /* returns 0 on success */
    BT_OP_POWER_OFF,
    BT_OP_HCI_CHANNEL_OPEN,   /* param: int[HCI_MAX_CHANNEL]; returns the number of descriptors */
    BT_OP_HCI_CHANNEL_CLOSE,
    BT_OP_INIT,               /* must end in a call of initCb */
    BT_OP_GET_LPM_TIMER,      /* param: uint32_t *milliseconds */
    BT_OP_LPM_ENABLE,
    BT_OP_LPM_DISABLE,
    BT_OP_WAKEUP_LOCK,
    BT_OP_WAKEUP_UNLOCK,
    BT_OP_EVENT_CALLBACK      /* param: HC_BT_HDR * */
} BtOpcodeT;

typedef void (*InitCallback)(BtOpResultT result);
typedef void *(*MallocCallback)(int size);
typedef void (*FreeCallback)(void *buf);
typedef size_t (*CmdXmitCallback)(uint16_t opcode, void *buf);

typedef struct {
    size_t size;
    InitCallback initCb;
    MallocCallback alloc;
    FreeCallback dealloc;
    CmdXmitCallback xmitCb;
} BtVendorCallbacksT;

typedef struct {
    size_t size;
    int (*init)(const BtVendorCallbacksT *cb, unsigned char *localBdaddr);
    int (*op)(BtOpcodeT opcode, void *param);
    void (*close)(void);
} BtVendorInterfaceT;

typedef struct {
    uint16_t event;
    uint16_t len;
    uint16_t offset;
    uint16_t layer_specific;
    uint8_t data[];
} HC_BT_HDR;

#endif
