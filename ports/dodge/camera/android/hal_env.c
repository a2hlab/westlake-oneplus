/*
 * Non-blocking Android NDK service lookup interposer for OnePlus 13 (dodge).
 *
 * Turns blocking AServiceManager_getService / waitForService calls into
 * immediate AServiceManager_checkService lookups against our private
 * /system/bin/servicemanager: services we actually start (such as
 * android.hardware.graphics.allocator.IAllocator/default) resolve in <1 ms,
 * while absent Android services return NULL immediately without 5-second waits.
 */
#include "bionic_cam_abi.h"

static void *check_service(const char *instance)
{
    static void *(*check)(const char *);
    if (!check) {
        void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
        if (lib) {
            check = (void *(*)(const char *))dlsym(lib, "AServiceManager_checkService");
        }
    }
    return check ? check(instance) : NULL;
}

__attribute__((visibility("default"))) void *AServiceManager_getService(const char *instance)
{
    return check_service(instance);
}

__attribute__((visibility("default"))) void *AServiceManager_waitForService(const char *instance)
{
    return check_service(instance);
}
