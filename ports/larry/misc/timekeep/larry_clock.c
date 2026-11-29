/*
 * larry-clock: keep the wall clock across reboots on the OnePlus Nord N30 5G (larry) under
 * OpenHarmony.
 *
 * The phone's only clock that runs while it is off is the PMIC's RTC (rtc-pm8xxx,
 * /sys/class/rtc/rtc0), and Linux may not set it: the device tree lacks "allow-set-time", as
 * is usual on Qualcomm phones.  It is a counter of seconds since the PMIC was last reset, and the
 * kernel starts the system clock from it (CONFIG_RTC_HCTOSYS), so every boot starts in 1970.
 * Android keeps the difference between the wall clock and that counter in a file and adds it
 * back at boot.  This does the same, with the file and format of the OnePlus 6 port's
 * "timekeep" (device/soc/qualcomm/sdm845/systemability/timekeep): /data/vendor/time/ats_2,
 * the offset in milliseconds as decimal text.
 *
 *   larry-clock restore   wall clock = RTC counter + stored offset.  Run once by init, as
 *                         root, before services start.
 *   larry-clock watch     stays, and stores the offset every time the wall clock is set (by
 *                         OpenHarmony's time service: Settings, network time, NTP; or by
 *                         anything else).  It needs no shutdown hook: between two settings
 *                         of the clock the offset does not change.
 *   larry-clock status    print what restore did on this boot, the counter, the stored offset
 *                         and what restore would set now.  Changes nothing.
 *
 * The counter has a resolution of one second, so a restored clock is within a second of the
 * one that was stored.  The error does not add up over reboots: the file is rewritten only
 * when the clock is set.  If the PMIC loses power (battery empty for long), the counter
 * starts again and the restored time is wrong until the clock is set once.
 *
 * Messages go to the kernel log (dmesg | grep larry-clock) when /dev/kmsg can be written
 * (root, or group system), and to stderr.  The kernel log of this phone is overwritten within
 * minutes, so restore also leaves its message in /dev/.larry-clock (a tmpfs: gone at the next
 * boot) with the uptime at which it ran; status prints it, and from the two it works out by how
 * much the clock has been set since.  That tells a clock that is right because restore worked
 * from one that network time corrected afterwards.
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
#define BOOT_RECORD "/dev/.larry-clock"     /* "UPTIME_MS SET_TO_MS MESSAGE" of this boot's restore */
#define SET_AFTER   1704067200LL    /* 2024-01-01: a clock before this has not been set */
#define FAR_FUTURE  7258118400LL    /* 2200-01-01: the watch timer never expires */

static int g_kernel_log = 1;    /* status only prints */
static char g_said[256];        /* the last message, without the program's name */

static void say(const char *format, ...)
{
    char text[256] = "<6>larry-clock: ";
    size_t head = strlen(text);
    va_list args;
    va_start(args, format);
    vsnprintf(text + head, sizeof(text) - head - 1, format, args);
    va_end(args);
    strcpy(g_said, text + head);
    strcat(text, "\n");
    fputs(text + 3, stderr);
    int fd = g_kernel_log ? open("/dev/kmsg", O_WRONLY | O_CLOEXEC) : -1;
    if (fd >= 0) {
        if (write(fd, text, strlen(text)) < 0) {
            /* nothing to do about it */
        }
        close(fd);
    }
}

/* A file that holds one non-negative decimal number. */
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

/* Counts like the wall clock, but nobody can set it. */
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
        say("wall clock %s is before the RTC counter (%lld s), nothing stored", utc(now, when, sizeof(when)), counter);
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
    say("%s: wall clock %s = RTC counter %lld s + offset %lld ms, stored in %s", why,
        utc(now, when, sizeof(when)), counter, offset, OFFSET_FILE);
    return 0;
}

/* What restore did on this boot: the last message, when it ran and what it set (-1: nothing). */
static void record(long long at, long long set_to)
{
    char text[320];
    int len = snprintf(text, sizeof(text), "%lld %lld %s\n", at, set_to, g_said);
    int fd = open(BOOT_RECORD, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        if (write(fd, text, (size_t)len) < 0) {
            /* nothing to do about it */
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
        /* the wall clock and the uptime clock run alike, except when the wall clock is set */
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
        say("%s: %s; no stored offset, the clock stays at the RTC counter (%lld s)", OFFSET_FILE, strerror(errno),
            counter);
        return 1;
    }
    long long target = counter * 1000 + offset;
    struct timespec to = {.tv_sec = (time_t)(target / 1000), .tv_nsec = (long)(target % 1000) * 1000000};
    if (clock_settime(CLOCK_REALTIME, &to) != 0) {
        say("clock_settime: %s, clock not restored", strerror(errno));
        return 1;
    }
    long long at = uptime_ms();
    say("wall clock restored to %s (RTC counter %lld s + stored offset %lld ms)", utc(target, when, sizeof(when)),
        counter, offset);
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
    printf("stored offset  %lld ms, written %s\n", offset, utc((long long)file.st_mtime * 1000, when, sizeof(when)));
    printf("restore gives  %s\nwall clock is  %s (%+lld ms)\n", utc(target, when, sizeof(when)),
        utc(now, is, sizeof(is)), now - target);
    return 0;
}

static int arm(int fd)
{
    struct itimerspec far = {.it_value = {.tv_sec = FAR_FUTURE}};
    return timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, NULL);
}

static int watch(void)
{
    /* A timer on the wall clock that the kernel cancels when the clock is set. */
    int fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
    if (fd < 0 || arm(fd) != 0) {
        say("timerfd: %s", strerror(errno));
        return 1;
    }
    /* The clock may have been set while nobody watched (this program restarted). */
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
        /* armed again before the clock is read: a second setting right now is not lost */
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
        return 0;       /* never a reason for init to complain */
    }
    if (argc == 2 && strcmp(argv[1], "watch") == 0) {
        return watch();
    }
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        g_kernel_log = 0;
        return status();
    }
    fprintf(stderr, "usage: larry-clock restore|watch|status\n");
    return 2;
}
