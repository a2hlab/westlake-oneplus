/*
 * What the phone's camera library needs from its surroundings and does not find in the
 * Android root directory under OpenHarmony.  Linked into every program that loads the
 * library.
 */
#include <dlfcn.h>
#include <stddef.h>

/*
 * The library asks Android's service manager for the OnePlus performance service at every
 * camera open, with the call that waits up to five seconds for a service to appear.  No
 * Android service runs here, so the answer is always "no", five seconds later.  The dynamic
 * linker looks in the program before the libraries, so this definition is the one the
 * camera library gets: one look, no waiting.
 */
__attribute__((visibility("default"))) void *AServiceManager_getService(const char *instance)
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
