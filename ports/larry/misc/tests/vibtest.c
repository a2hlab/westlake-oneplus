/*
 * vibtest: ask OpenHarmony's vibrator service (system ability 3602, MiscDeviceService in the
 * "sensors" process) for a vibration through the public NDK API (libohvibrator.z.so), and
 * watch what the kernel's motor driver does meanwhile.  Test tool; not for the image.
 *
 * The service wants ohos.permission.VIBRATE: run it as
 *     as-token foundation vibtest once 100
 *
 * usage: vibtest once MS          OH_Vibrator_PlayVibration(MS), sample sysfs until it is over
 *        vibtest cancel MS AFTER  the same, and OH_Vibrator_Cancel() after AFTER ms
 *        vibtest watch MS         only sample sysfs for MS ms (someone else vibrates)
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sensors/vibrator.h>

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static long attr(const char *name)
{
    char path[64], text[24] = {0};
    snprintf(path, sizeof(path), "/sys/class/leds/vibrator/%s", name);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    long got = read(fd, text, sizeof(text) - 1);
    close(fd);
    return got > 0 ? strtol(text, NULL, 10) : -1;
}

/* Sample state (motor on) and duration (ms left on the kernel timer) every 2 ms for `ms`,
 * print every change and the measured on-time. */
static void watch(uint64_t t0, long ms)
{
    long last_state = -2;
    uint64_t on_at = 0, on_total = 0;
    for (;;) {
        uint64_t t = now_us();
        long state = attr("state");
        long left = attr("duration");
        if (state != last_state) {
            printf("  t=%6.1f ms  state=%ld  kernel timer left=%ld ms\n", (t - t0) / 1000.0, state, left);
            if (state == 1) {
                on_at = t;
            } else if (last_state == 1) {
                on_total += t - on_at;
            }
            last_state = state;
        }
        if (t - t0 > (uint64_t)ms * 1000) {
            if (last_state == 1) {
                on_total += t - on_at;
            }
            break;
        }
        usleep(2000);
    }
    printf("  motor on for %.0f ms in a %ld ms window (sampled every 2 ms)\n", on_total / 1000.0, ms);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) {
        fprintf(stderr, "usage: vibtest once MS | cancel MS AFTER | watch MS\n");
        return 2;
    }
    long ms = strtol(argv[2], NULL, 10);
    uint64_t t0 = now_us();
    if (strcmp(argv[1], "watch") == 0) {
        watch(t0, ms);
        return 0;
    }
    Vibrator_Attribute attribute = {.usage = VIBRATOR_USAGE_UNKNOWN};
    int32_t ret = OH_Vibrator_PlayVibration((int32_t)ms, attribute);
    printf("OH_Vibrator_PlayVibration(%ld) = %d  (%.1f ms)\n", ms, ret, (now_us() - t0) / 1000.0);
    if (ret != 0) {
        return 1;
    }
    if (strcmp(argv[1], "cancel") == 0 && argc > 3) {
        long after = strtol(argv[3], NULL, 10);
        watch(t0, after);
        uint64_t t1 = now_us();
        ret = OH_Vibrator_Cancel();
        printf("OH_Vibrator_Cancel() = %d at t=%.1f ms (%.1f ms)\n", ret, (t1 - t0) / 1000.0, (now_us() - t1) / 1000.0);
        watch(t0, after + 60);
        return ret != 0;
    }
    watch(t0, ms + 60);
    return 0;
}
