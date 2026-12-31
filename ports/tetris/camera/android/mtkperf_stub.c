/*
 * No-op stub for MediaTek PowerHAL client (libmtkperf_client_vendor.so).
 * Prevents libmtkcam_perfctrl.so from blocking 5s inside MtkCameraDeviceSession::open()
 * waiting for Android's mtkpower daemon.
 */
#include <stdint.h>

int perf_lock_acq(int handle, int duration, int *list, int numArgs) {
    (void)duration;
    (void)list;
    (void)numArgs;
    return handle > 0 ? handle : 1;
}

int perf_lock_rel(int handle) {
    (void)handle;
    return 0;
}

int perf_lock_rel_async(int handle) {
    (void)handle;
    return 0;
}

int perf_cus_lock_hint(int hint, int duration) {
    (void)hint;
    (void)duration;
    return 1;
}

int perf_lock_rsc_req(int handle, int duration, int *list, int numArgs) {
    (void)duration;
    (void)list;
    (void)numArgs;
    return handle > 0 ? handle : 1;
}

int perf_lock_rsc_rel(int handle) {
    (void)handle;
    return 0;
}
