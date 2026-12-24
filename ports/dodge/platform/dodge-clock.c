/*
 * dodge-clock: keep the wall clock across reboots on the OnePlus 13 (dodge / SM8750)
 * under OpenHarmony 7.0.
 *
 * Adapted from ports/larry/misc/timekeep/larry_clock.c.
 *
 * The PMIC RTC (rtc-pm8xxx on pmk8550, /sys/class/rtc/rtc0) is a monotonic read-only
 * counter of seconds since the PMIC last lost power, so Linux boots into 1970 until
 * network time syncs.  dodge-clock stores (wall_clock_ms - rtc0_s * 1000) as decimal
 * text in /data/vendor/time/ats_2 and restores it in pre-init before services start.
 *
 *   dodge-clock restore   wall clock = RTC counter + stored offset (run synchronously in pre-init)
 *   dodge-clock watch     persist the offset whenever CLOCK_REALTIME is set (via TFD_TIMER_CANCEL_ON_SET)
 *   dodge-clock status    print boot restore record, RTC counter, stored offset, and drift
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define RTC_COUNTER "/sys/class/rtc/rtc0/since_epoch"
#define OFFSET_FILE "/data/vendor/time/ats_2"
#define OFFSET_NEW  OFFSET_FILE ".new"
#define BOOT_RECORD "/dev/.dodge-clock"     /* "UPTIME_MS SET_TO_MS MESSAGE" of this boot's restore */
#define SET_AFTER   1704067200LL            /* 2024-01-01: a clock before this has not been set */
#define FAR_FUTURE  7258118400LL            /* 2200-01-01: the watch timer never expires */

static int g_kernel_log = 1;
static char g_said[256];

static void say(const char *format, ...)
{
    char text[256] = "<6>dodge-clock: ";
    size_t head = strlen(text);
    va_list args;
    va_start(args, format);
    vsnprintf(text + head, sizeof(text) - head - 2, format, args);
    va_end(args);
    snprintf(g_said, sizeof(g_said), "%s", text + head);
    strcat(text, "\n");
    fputs(text + 3, stderr);
    int fd = g_kernel_log ? open("/dev/kmsg", O_WRONLY | O_CLOEXEC) : -1;
    if (fd >= 0) {
        if (write(fd, text, strlen(text)) < 0) {
            /* best effort */
        }
        close(fd);
    }
}

static int read_number(const char *path, long long *value)
{
    char text[32] = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t got = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (got <= 0 || text[0] < '0' || text[0] > '9') {
        errno = EINVAL;
        return -1;
    }
    char *end = NULL;
    *value = strtoll(text, &end, 10);
    if (*end != 0 && *end != '\n') {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static long long wall_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static long long uptime_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_BOOTTIME, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static const char *utc(long long ms, char *text, size_t size)
{
    time_t seconds = (time_t)(ms / 1000);
    struct tm tm;
    gmtime_r(&seconds, &tm);
    strftime(text, size, "%Y-%m-%d %H:%M:%S UTC", &tm);
    return text;
}

static int store(const char *why)
{
    long long counter;
    char when[40];
    if (read_number(RTC_COUNTER, &counter) != 0) {
        say("%s: %s, nothing stored", RTC_COUNTER, strerror(errno));
        return -1;
    }
    long long now = wall_ms();
    long long offset = now - counter * 1000;
    if (offset < 0) {
        say("wall clock %s is before the RTC counter (%lld s), nothing stored",
            utc(now, when, sizeof(when)), counter);
        return -1;
    }
    char text[32];
    int len = snprintf(text, sizeof(text), "%lld\n", offset);
    int fd = open(OFFSET_NEW, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, text, (size_t)len) != len || fsync(fd) != 0) {
        say("%s: %s, offset NOT stored", OFFSET_NEW, strerror(errno));
        if (fd >= 0) {
            close(fd);
        }
        return -1;
    }
    close(fd);
    if (rename(OFFSET_NEW, OFFSET_FILE) != 0) {
        say("%s: %s, offset NOT stored", OFFSET_FILE, strerror(errno));
        return -1;
    }
    say("%s: wall clock %s = RTC counter %lld s + offset %lld ms, stored in %s",
        why, utc(now, when, sizeof(when)), counter, offset, OFFSET_FILE);
    return 0;
}

static void record(long long at, long long set_to)
{
    char text[320];
    int len = snprintf(text, sizeof(text), "%lld %lld %s\n", at, set_to, g_said);
    int fd = open(BOOT_RECORD, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        if (write(fd, text, (size_t)len) < 0) {
            /* best effort */
        }
        close(fd);
    }
}

static void print_record(void)
{
    char text[400] = {0};
    long long at, set_to;
    int used = 0;
    int fd = open(BOOT_RECORD, O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
    if (fd >= 0) {
        close(fd);
    }
    if (got <= 0 || sscanf(text, "%lld %lld %n", &at, &set_to, &used) != 2) {
        printf("at boot        no %s: restore has not run on this boot\n", BOOT_RECORD);
        return;
    }
    text[strcspn(text, "\n")] = 0;
    printf("at boot        %s, at %lld.%02lld s of uptime\n", text + used, at / 1000, at % 1000 / 10);
    if (set_to >= 0) {
        printf("since then     the clock was set by %+lld ms in all (0: nobody has set it)\n",
               wall_ms() - (set_to + uptime_ms() - at));
    }
}

static int restore(void)
{
    long long counter, offset;
    char when[40];
    if (read_number(RTC_COUNTER, &counter) != 0) {
        say("%s: %s, clock not restored", RTC_COUNTER, strerror(errno));
        return 1;
    }
    if (read_number(OFFSET_FILE, &offset) != 0) {
        say("%s: %s; no stored offset, the clock stays at the RTC counter (%lld s)",
            OFFSET_FILE, strerror(errno), counter);
        return 1;
    }
    long long target = counter * 1000 + offset;
    struct timespec to = {
        .tv_sec = (time_t)(target / 1000),
        .tv_nsec = (long)(target % 1000) * 1000000,
    };
    if (clock_settime(CLOCK_REALTIME, &to) != 0) {
        say("clock_settime: %s, clock not restored", strerror(errno));
        return 1;
    }
    long long at = uptime_ms();
    say("wall clock restored to %s (RTC counter %lld s + stored offset %lld ms)",
        utc(target, when, sizeof(when)), counter, offset);
    record(at, target);
    return 0;
}

static int status(void)
{
    long long counter, offset;
    char when[40], is[40];
    struct stat file;
    print_record();
    if (read_number(RTC_COUNTER, &counter) != 0) {
        printf("RTC counter    %s: %s\n", RTC_COUNTER, strerror(errno));
        return 1;
    }
    printf("RTC counter    %lld s\n", counter);
    if (read_number(OFFSET_FILE, &offset) != 0 || stat(OFFSET_FILE, &file) != 0) {
        printf("stored offset  none (%s: %s)\n", OFFSET_FILE, strerror(errno));
        return 1;
    }
    long long target = counter * 1000 + offset, now = wall_ms();
    printf("stored offset  %lld ms, written %s\n", offset,
           utc((long long)file.st_mtime * 1000, when, sizeof(when)));
    printf("restore gives  %s\nwall clock is  %s (%+lld ms)\n",
           utc(target, when, sizeof(when)), utc(now, is, sizeof(is)), now - target);
    return 0;
}

static int arm(int fd)
{
    struct itimerspec far = {.it_value = {.tv_sec = FAR_FUTURE}};
    return timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, NULL);
}

static int watch(void)
{
    int fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
    if (fd < 0 || arm(fd) != 0) {
        say("timerfd: %s", strerror(errno));
        return 1;
    }
    long long counter, offset, now = wall_ms();
    if (now / 1000 >= SET_AFTER && read_number(RTC_COUNTER, &counter) == 0 &&
        (read_number(OFFSET_FILE, &offset) != 0 || llabs(now - (counter * 1000 + offset)) >= 2000)) {
        store("clock differs from the stored offset at start");
    }
    for (;;) {
        uint64_t expirations;
        if (read(fd, &expirations, sizeof(expirations)) >= 0 || errno == EINTR) {
            continue;
        }
        if (errno != ECANCELED) {
            say("timerfd read: %s", strerror(errno));
            return 1;
        }
        if (arm(fd) != 0) {
            say("timerfd: %s", strerror(errno));
            return 1;
        }
        store("clock was set");
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "restore") == 0) {
        if (restore() != 0) {
            record(uptime_ms(), -1);
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "watch") == 0) {
        return watch();
    }
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        g_kernel_log = 0;
        return status();
    }
    fprintf(stderr, "usage: dodge-clock restore|watch|status\n");
    return 2;
}
