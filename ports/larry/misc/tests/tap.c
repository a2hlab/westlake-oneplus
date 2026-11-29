/*
 * tap: put one finger tap into a touch screen's event device, as the touch driver would.
 *
 *   tap X Y [HOLD_MS] [DEVICE_NAME]      (default device name: touchpanel)
 *
 * X and Y are screen pixels (SCREEN=WIDTHxHEIGHT in the environment, default 1080x2400) and are
 * scaled to the device's own coordinate range, which on the N30 is four times finer.
 *
 * Events written to an evdev node enter the kernel's input core like the driver's own, so
 * they take the same road to the system as a real touch, including an exclusive grab
 * (EVIOCGRAB) by another process.  Used to check that touches are held back while the N30's
 * display is dark and arrive again afterwards.  Multi-touch protocol B, slot 0.
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int open_named(const char *want)
{
    DIR *dir = opendir("/dev/input");
    struct dirent *e;
    int found = -1;
    while (dir != NULL && found < 0 && (e = readdir(dir)) != NULL) {
        char path[64], name[80] = {0};
        if (strncmp(e->d_name, "event", 5) != 0) {
            continue;
        }
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 && strcmp(name, want) == 0) {
            found = fd;
        } else {
            close(fd);
        }
    }
    if (dir != NULL) {
        closedir(dir);
    }
    return found;
}

static int put(int fd, int type, int code, int value)
{
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    return write(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev) ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: tap X Y [HOLD_MS] [DEVICE_NAME]\n");
        return 2;
    }
    int x = atoi(argv[1]), y = atoi(argv[2]);
    int hold = argc > 3 ? atoi(argv[3]) : 60;
    int fd = open_named(argc > 4 ? argv[4] : "touchpanel");
    if (fd < 0) {
        fprintf(stderr, "tap: touch device not found\n");
        return 1;
    }
    int width = 1080, height = 2400;
    const char *screen = getenv("SCREEN");
    struct input_absinfo ax, ay, ap;
    if (screen != NULL && sscanf(screen, "%dx%d", &width, &height) != 2) {
        fprintf(stderr, "tap: SCREEN must be WIDTHxHEIGHT\n");
        return 2;
    }
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) < 0 || ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) < 0 ||
        ioctl(fd, EVIOCGABS(ABS_MT_PRESSURE), &ap) < 0) {
        fprintf(stderr, "tap: cannot read the device's axis ranges\n");
        return 1;
    }
    x = ax.minimum + (int)((long long)x * (ax.maximum - ax.minimum + 1) / width);
    y = ay.minimum + (int)((long long)y * (ay.maximum - ay.minimum + 1) / height);
    int bad = 0;
    bad |= put(fd, EV_ABS, ABS_MT_SLOT, 0);
    bad |= put(fd, EV_ABS, ABS_MT_TRACKING_ID, 4242);
    bad |= put(fd, EV_ABS, ABS_MT_POSITION_X, x);
    bad |= put(fd, EV_ABS, ABS_MT_POSITION_Y, y);
    bad |= put(fd, EV_ABS, ABS_MT_TOUCH_MAJOR, 6);
    bad |= put(fd, EV_ABS, ABS_MT_WIDTH_MAJOR, 6);
    bad |= put(fd, EV_ABS, ABS_MT_PRESSURE, ap.maximum);
    bad |= put(fd, EV_KEY, BTN_TOUCH, 1);
    bad |= put(fd, EV_SYN, SYN_REPORT, 0);
    usleep(hold * 1000);
    bad |= put(fd, EV_ABS, ABS_MT_SLOT, 0);
    bad |= put(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
    bad |= put(fd, EV_KEY, BTN_TOUCH, 0);
    bad |= put(fd, EV_SYN, SYN_REPORT, 0);
    close(fd);
    if (bad) {
        fprintf(stderr, "tap: write failed\n");
        return 1;
    }
    printf("tap sent at device position %d %d\n", x, y);
    return 0;
}
