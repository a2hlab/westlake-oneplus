/*
 * dodge-touchd: userspace uinput touchscreen bridge + display-resume helper for OnePlus 13 (dodge).
 *
 * The stock Synaptics S3910 touchpanel kernel module (oplus_bsp_tp_tcm_S3910 / touchpanel)
 * advertises zero-range ABS axes (ABS_PRESSURE, ABS_MT_WIDTH_MAJOR, ABS_MT_TOOL_TYPE,
 * ABS_MT_PRESSURE all [0..0]), which causes OpenHarmony's libinput/MultimodalInput to reject
 * /dev/input/event7.  This daemon grabs the raw "touchpanel" evdev node and re-emits the
 * multitouch protocol-B stream on a clean /dev/uinput direct touchscreen with valid axis ranges,
 * and also sends /sys/kernel/oplus_display/notify_panel_blank=1 on DPMS Off->On transitions.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define TOUCH_NAME "touchpanel"
#define DPMS_PATH  "/sys/class/drm/card0-DSI-1/dpms"
#define NOTIFY_PATH "/sys/kernel/oplus_display/notify_panel_blank"

static void kmsg(const char *msg)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)!write(fd, msg, strlen(msg));
        close(fd);
    }
}

static int panel_is_on(void)
{
    int fd = open(DPMS_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[16] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    return strncmp(buf, "On", 2) == 0 ? 1 : 0;
}

static void notify_unblank(void)
{
    int fd = open(NOTIFY_PATH, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)!write(fd, "1", 1);
        close(fd);
    }
}

static int open_raw_touch(void)
{
    DIR *dir = opendir("/dev/input");
    if (!dir) return -1;
    struct dirent *ent;
    int found = -1;
    while (found < 0 && (ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "event", 5) != 0) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[96] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            strcmp(name, TOUCH_NAME) == 0) {
            found = fd;
        } else {
            close(fd);
        }
    }
    closedir(dir);
    return found;
}

static void set_uinput_abs(int ufd, uint16_t code, int32_t min_v, int32_t max_v)
{
    struct uinput_abs_setup abs_setup;
    memset(&abs_setup, 0, sizeof(abs_setup));
    abs_setup.code = code;
    abs_setup.absinfo.minimum = min_v;
    abs_setup.absinfo.maximum = max_v;
    (void)ioctl(ufd, UI_SET_ABSBIT, code);
    (void)ioctl(ufd, UI_ABS_SETUP, &abs_setup);
}

static int create_uinput_touch(int raw_fd)
{
    struct input_absinfo ax = {0}, ay = {0};
    int32_t max_x = 23040, max_y = 50688;
    if (ioctl(raw_fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > 0)
        max_x = ax.maximum;
    if (ioctl(raw_fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0 && ay.maximum > 0)
        max_y = ay.maximum;

    int ufd = -1;
    for (int i = 0; i < 50 && ufd < 0; i++) {
        ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (ufd < 0) usleep(100000);
    }
    if (ufd < 0) {
        kmsg("<3>dodge-touchd: failed to open /dev/uinput\n");
        return -1;
    }

    (void)ioctl(ufd, UI_SET_EVBIT, EV_SYN);
    (void)ioctl(ufd, UI_SET_EVBIT, EV_KEY);
    (void)ioctl(ufd, UI_SET_EVBIT, EV_ABS);
    (void)ioctl(ufd, UI_SET_KEYBIT, BTN_TOUCH);
    (void)ioctl(ufd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);

    set_uinput_abs(ufd, ABS_MT_SLOT, 0, 9);
    set_uinput_abs(ufd, ABS_MT_TRACKING_ID, 0, 65535);
    set_uinput_abs(ufd, ABS_MT_POSITION_X, 0, max_x);
    set_uinput_abs(ufd, ABS_MT_POSITION_Y, 0, max_y);
    set_uinput_abs(ufd, ABS_MT_TOUCH_MAJOR, 0, 255);
    set_uinput_abs(ufd, ABS_MT_TOUCH_MINOR, 0, 255);
    set_uinput_abs(ufd, ABS_MT_PRESSURE, 0, 255);

    struct uinput_setup usetup;
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_SPI;
    usetup.id.vendor = 0x06cb;
    usetup.id.product = 0x3910;
    usetup.id.version = 1;
    snprintf(usetup.name, sizeof(usetup.name), "dodge-touchscreen");

    if (ioctl(ufd, UI_DEV_SETUP, &usetup) < 0 || ioctl(ufd, UI_DEV_CREATE) < 0) {
        kmsg("<3>dodge-touchd: UI_DEV_CREATE failed\n");
        close(ufd);
        return -1;
    }
    return ufd;
}

static bool should_forward(const struct input_event *ev)
{
    if (ev->type == EV_SYN) return true;
    if (ev->type == EV_KEY && ev->code == BTN_TOUCH) return true;
    if (ev->type == EV_ABS) {
        switch (ev->code) {
        case ABS_MT_SLOT:
        case ABS_MT_TRACKING_ID:
        case ABS_MT_POSITION_X:
        case ABS_MT_POSITION_Y:
        case ABS_MT_TOUCH_MAJOR:
        case ABS_MT_TOUCH_MINOR:
            return true;
        default:
            return false;
        }
    }
    return false;
}

int main(void)
{
    int raw_fd = -1;
    for (int i = 0; i < 100 && raw_fd < 0; i++) {
        raw_fd = open_raw_touch();
        if (raw_fd < 0) usleep(200000);
    }
    if (raw_fd < 0) {
        kmsg("<3>dodge-touchd: touchpanel input device not found\n");
        return 1;
    }

    int ufd = create_uinput_touch(raw_fd);
    if (ufd < 0) {
        close(raw_fd);
        return 1;
    }

    (void)ioctl(raw_fd, EVIOCGRAB, 1);
    kmsg("<6>dodge-touchd: bridging Synaptics touchpanel -> uinput dodge-touchscreen\n");

    int last_on = panel_is_on();
    struct pollfd pfd = { .fd = raw_fd, .events = POLLIN };
    struct input_event evs[64];

    for (;;) {
        int pr = poll(&pfd, 1, 100);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            ssize_t n = read(raw_fd, evs, sizeof(evs));
            if (n > 0) {
                size_t count = (size_t)n / sizeof(struct input_event);
                for (size_t i = 0; i < count; i++) {
                    if (should_forward(&evs[i])) {
                        (void)!write(ufd, &evs[i], sizeof(evs[i]));
                    }
                }
            }
        }
        int on = panel_is_on();
        if (on == 1 && last_on == 0) {
            usleep(150000);
            if (panel_is_on() == 1) {
                notify_unblank();
                kmsg("<6>dodge-touchd: panel resumed, sent notify_panel_blank=1\n");
            } else {
                on = 0;
            }
        }
        if (on >= 0) last_on = on;
    }
    return 0;
}
