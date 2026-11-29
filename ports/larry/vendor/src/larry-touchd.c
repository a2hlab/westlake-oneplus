/*
 * larry-touchd: keep the touch panel in step with the display on the OnePlus Nord N30 5G.
 *
 * 1. Display dark, panel powered.  The composer does not power the panel down (it shows no
 *    picture after the kernel re-initialises it, see the composer patch "keep panel powered"):
 *    "display off" is backlight 0 with the panel still scanning out, so the touch controller
 *    keeps reporting.  While the backlight is 0 this daemon holds the touch input device
 *    exclusively (EVIOCGRAB) and discards its events, so nothing reaches the system from a
 *    screen nobody can see.  The grab is taken between touches, so the input service never
 *    keeps a finger that went down before it.
 *
 * 2. Panel really powered down and up again (only when the composer is switched back to DPMS
 *    for debugging).  The touch driver suspends and resumes on a kernel notifier that the OPLUS
 *    display driver sends from dsi_display_oplus_set_power(), i.e. from the SDE connector's
 *    "LP" property that Android's composer uses.  DPMS never reaches that function, so after
 *    the panel comes back touch stays suspended.  The display driver offers the same
 *    notification from user space (/sys/kernel/oplus_display/notify_panel_blank, "1" =
 *    unblank); it is sent on every DPMS off -> on transition.
 *
 * Cost: three short sysfs reads ten times a second.
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define DPMS       "/sys/class/drm/card0-DSI-1/dpms"
#define BACKLIGHT  "/sys/class/backlight/panel0-backlight/brightness"
#define NOTIFY     "/sys/kernel/oplus_display/notify_panel_blank"
#define TOUCH_NAME "touchpanel"
#define POLL_US    100000
#define SETTLE_US  150000    /* let the panel-on commit finish before the touch IC resumes */
#define FINGER_WAIT_POLLS 30 /* something resting on the dark screen: take the device anyway after 3 s */

static int read_start(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n <= 0) {
        return -1;
    }
    buf[n] = 0;
    return 0;
}

/* 1 = panel powered, 0 = powered down, -1 = unknown */
static int panel_on(void)
{
    char buf[16];
    if (read_start(DPMS, buf, sizeof(buf)) != 0) {
        return -1;
    }
    return strncmp(buf, "On", 2) == 0;
}

/* 1 = backlight 0, 0 = lit, -1 = unknown */
static int backlight_dark(void)
{
    char buf[16];
    unsigned level = 0;
    if (read_start(BACKLIGHT, buf, sizeof(buf)) != 0 || sscanf(buf, "%u", &level) != 1) {
        return -1;
    }
    return level == 0;
}

static void kmsg(const char *text)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)!write(fd, text, strlen(text));
        close(fd);
    }
}

static void notify_unblank(void)
{
    int fd = open(NOTIFY, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        kmsg("larry-touchd: cannot open " NOTIFY "\n");
        return;
    }
    if (write(fd, "1", 1) != 1) {
        kmsg("larry-touchd: notify write failed\n");
    }
    close(fd);
}

/* The touch screen's event device, found by name: the numbering is not fixed. */
static int open_touch(void)
{
    DIR *dir = opendir("/dev/input");
    if (dir == NULL) {
        return -1;
    }
    struct dirent *e;
    int found = -1;
    while (found < 0 && (e = readdir(dir)) != NULL) {
        char path[64];
        char name[80] = {0};
        if (strncmp(e->d_name, "event", 5) != 0) {
            continue;
        }
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 && strcmp(name, TOUCH_NAME) == 0) {
            found = fd;
        } else {
            close(fd);
        }
    }
    closedir(dir);
    return found;
}

static int finger_down(int fd)
{
    unsigned char keys[KEY_MAX / 8 + 1] = {0};
    if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0) {
        return 0;
    }
    return (keys[BTN_TOUCH / 8] >> (BTN_TOUCH % 8)) & 1;
}

static void discard_events(int fd)
{
    struct input_event ev[64];
    while (read(fd, ev, sizeof(ev)) > 0) {
    }
}

int main(void)
{
    int last_on = panel_on();
    int held = -1;      /* fd holding the touch device while the display is dark */
    int waited = 0;
    int complained = 0;

    kmsg("larry-touchd: watching " DPMS " and " BACKLIGHT "\n");
    for (;;) {
        usleep(POLL_US);

        int on = panel_on();
        if (on == 1 && last_on == 0) {
            usleep(SETTLE_US);
            if (panel_on() == 1) {
                notify_unblank();
                kmsg("larry-touchd: panel powered up, touch resume sent\n");
            } else {
                on = 0;
            }
        }
        if (on >= 0) {
            last_on = on;
        }

        int dark = backlight_dark();
        if (dark == 1 && on == 1) {
            if (held >= 0) {
                discard_events(held);
                continue;
            }
            int fd = open_touch();
            if (fd < 0) {
                if (!complained) {
                    kmsg("larry-touchd: no input device named " TOUCH_NAME "\n");
                    complained = 1;
                }
                continue;
            }
            if (finger_down(fd) && ++waited < FINGER_WAIT_POLLS) {
                close(fd);
                continue;
            }
            waited = 0;
            if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                held = fd;
                kmsg("larry-touchd: display dark, touch input held back\n");
            } else {
                close(fd);
                if (!complained) {
                    kmsg("larry-touchd: cannot take the touch device\n");
                    complained = 1;
                }
            }
        } else if (dark == 0 || on == 0) {
            waited = 0;
            if (held >= 0) {
                ioctl(held, EVIOCGRAB, 0);
                close(held);
                held = -1;
                kmsg("larry-touchd: display lit, touch input released\n");
            }
        }
    }
    return 0;
}
