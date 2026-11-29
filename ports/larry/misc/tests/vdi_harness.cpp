/*
 * vdi-harness: run the vibrator VDI library against a directory of named pipes instead of
 * the motor's sysfs files, and print with a time stamp what it writes there.  Test tool;
 * not for the image.
 *
 * Used for what cannot be tried on the motor: vibrations longer than the kernel driver's
 * 15 s, which the library keeps going by starting the kernel's timer again.  The library
 * under test is the same source built with LARRY_VIBRATOR_SYSFS_DIR pointing at DIR
 * (build_oh.py harness).
 *
 * usage: vdi-harness LIBRARY DIR SCENARIO
 *   SCENARIO  long     StartOnce(16500), wait for its end
 *             longer   StartOnce(31000), wait for its end
 *             stop     StartOnce(40000), Stop after 3 s, then 16 s in which nothing may happen
 *             short    StartOnce(2000), 300 ms later StartOnce(20)
 */
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ivibrator_interface_vdi.h"

using namespace OHOS::HDI::Vibrator::V1_1;

static uint64_t g_t0;
static int g_fds[2];
static const char *g_names[2] = {"duration", "activate"};

static uint64_t NowMs()
{
    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

static void *Reader(void *)
{
    struct pollfd fds[2] = {{g_fds[0], POLLIN, 0}, {g_fds[1], POLLIN, 0}};
    for (;;) {
        if (poll(fds, 2, -1) <= 0) {
            continue;
        }
        for (int i = 0; i < 2; i++) {
            if ((fds[i].revents & POLLIN) == 0) {
                continue;
            }
            char text[64] = {0};
            if (read(fds[i].fd, text, sizeof(text) - 1) > 0) {
                printf("  t=%7llu ms  %s <- %s\n", static_cast<unsigned long long>(NowMs() - g_t0), g_names[i], text);
            }
        }
    }
    return nullptr;
}

static void Say(const char *what)
{
    printf("t=%7llu ms  %s\n", static_cast<unsigned long long>(NowMs() - g_t0), what);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc != 4) {
        fprintf(stderr, "usage: vdi-harness LIBRARY DIR long|longer|stop|short\n");
        return 2;
    }
    std::string dir = argv[2];
    mkdir(dir.c_str(), 0755);
    for (int i = 0; i < 2; i++) {
        std::string path = dir + "/" + g_names[i];
        unlink(path.c_str());
        if (mkfifo(path.c_str(), 0666) != 0 || (g_fds[i] = open(path.c_str(), O_RDWR | O_NONBLOCK)) < 0) {
            fprintf(stderr, "%s: %s\n", path.c_str(), strerror(errno));
            return 1;
        }
    }
    FILE *state = fopen((dir + "/state").c_str(), "w");
    if (state != nullptr) {
        fputs("0\n", state);
        fclose(state);
    }

    void *lib = dlopen(argv[1], RTLD_NOW);
    if (lib == nullptr) {
        fprintf(stderr, "dlopen %s: %s\n", argv[1], dlerror());
        return 1;
    }
    struct HdfVdiBase **desc = static_cast<struct HdfVdiBase **>(dlsym(lib, "hdfVdiDesc"));
    if (desc == nullptr || *desc == nullptr || (*desc)->CreateVdiInstance(*desc) != 0) {
        fprintf(stderr, "no VDI in %s\n", argv[1]);
        return 1;
    }
    IVibratorInterfaceVdi *vdi = reinterpret_cast<VdiWrapperVibrator *>(*desc)->vibratorModule;
    printf("VDI module version %u, Init() = %d\n", (*desc)->moduleVersion, vdi->Init());

    pthread_t reader;
    pthread_create(&reader, nullptr, Reader, nullptr);
    g_t0 = NowMs();
    std::string scenario = argv[3];
    if (scenario == "long") {
        Say("StartOnce(16500)");
        printf("  = %d\n", vdi->StartOnce(16500));
        sleep(18);
    } else if (scenario == "longer") {
        Say("StartOnce(31000)");
        printf("  = %d\n", vdi->StartOnce(31000));
        sleep(33);
    } else if (scenario == "stop") {
        Say("StartOnce(40000)");
        printf("  = %d\n", vdi->StartOnce(40000));
        sleep(3);
        Say("Stop(VDI_VIBRATOR_MODE_ONCE)");
        printf("  = %d\n", vdi->Stop(VDI_VIBRATOR_MODE_ONCE));
        sleep(16);
    } else if (scenario == "short") {
        Say("StartOnce(2000)");
        printf("  = %d\n", vdi->StartOnce(2000));
        usleep(300 * 1000);
        Say("StartOnce(20)");
        printf("  = %d\n", vdi->StartOnce(20));
        sleep(1);
    } else {
        fprintf(stderr, "unknown scenario %s\n", argv[3]);
        return 2;
    }
    Say("end");
    return 0;
}
