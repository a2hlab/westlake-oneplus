/* Lets the kernel's QMI message tables (drivers/net/wireless/ath/ath10k/qmi_wlfw_v01.[ch] of
 * the phone's kernel source, unmodified, taken from there at build time) compile
 * against libqrtr's user-space copy of the same encoder: the structures have the same
 * names and fields, only the integer type names differ. */
#ifndef N30_COMPAT_QMI_H
#define N30_COMPAT_QMI_H
#include <stddef.h>
#include <stdint.h>
#include <libqrtr.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#endif
