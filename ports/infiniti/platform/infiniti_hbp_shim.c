/*
 * libinfiniti_hbp_shim.so: minimal LD_PRELOAD shim for OnePlus 15 (SM8850)
 * OPLUS HBP5 host-based touch daemon (/odm/bin/hw/vendor-oplus-hardware-touch-V2-hbp5-service).
 *
 * Inside the OpenHarmony read-only Android chroot there is no Android
 * servicemanager, so libbinder_ndk's AServiceManager_addService() and
 * ABinderProcess_joinThreadPool() spin-wait at 100% CPU on the main thread
 * after the 5 HBP5 worker threads (touchDaemon, touchInsertion, touchMonitor,
 * and /dev/hbp_core pollers) are already running. Stubbing those five C
 * entrypoints keeps the main thread parked in pause() at 0% CPU and avoids
 * touching OpenHarmony's binderfs.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern int pause(void);

bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t num_threads)
{
    (void)num_threads;
    return true;
}

int32_t AServiceManager_addService(void *binder, const char *instance)
{
    (void)binder;
    (void)instance;
    return 0; /* STATUS_OK */
}

void *AServiceManager_checkService(const char *instance)
{
    (void)instance;
    return NULL;
}

bool AServiceManager_isDeclared(const char *instance)
{
    (void)instance;
    return false;
}

void ABinderProcess_joinThreadPool(void)
{
    for (;;) {
        (void)pause();
    }
}
