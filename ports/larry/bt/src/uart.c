/*
 * The Bluetooth UART (/dev/ttyHS0, the downstream msm_geni_serial "hs" port).
 *
 * Two things about this driver shape everything here:
 *  - The port runtime-suspends 150 ms after its last use unless user space holds a clock vote
 *    (ioctl TIOCPMGET, released with TIOCPMPUT).  Suspended, it neither sends nor receives and
 *    ignores RTS changes.  Android's HAL holds the vote while the link is awake; so do we.
 *    (While a vote is held the kernel refuses system suspend: "Active userspace vote".)
 *  - Any baud rate needs BOTHER (termios2); the controller runs at 3.2 Mbaud.
 */
#include <asm/termbits.h>   /* struct termios2, BOTHER: the kernel's, libc's <termios.h> is not used here */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "larry_bt.h"

#define K_TCGETS2   _IOR('T', 0x2A, struct termios2)
#define K_TCSETS2   _IOW('T', 0x2B, struct termios2)
#define K_TCSBRK    0x5409
#define K_TCFLSH    0x540B
#define K_TIOCMGET  0x5415
#define K_TIOCMSET  0x5418
#define K_TIOCM_RTS 0x004
#define K_TIOCPMGET 0x544D   /* msm_geni_serial: clock vote on */
#define K_TIOCPMPUT 0x544E   /* clock vote off */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int uart_clock_vote(int fd, int on)
{
    if (ioctl(fd, on ? K_TIOCPMGET : K_TIOCPMPUT, 0) < 0) {
        LOGE("uart: clock vote %s: %s", on ? "on" : "off", strerror(errno));
        return -1;
    }
    return 0;
}

int uart_open(const char *dev)
{
    int fd = open(dev, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) {
        LOGE("uart: open %s: %s", dev, strerror(errno));
        return -1;
    }
    if (uart_clock_vote(fd, 1) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void uart_close(int fd)
{
    if (fd >= 0) {
        close(fd);   /* the driver drops our clock vote with the last close */
    }
}

int uart_config(int fd, unsigned baud, int hw_flow)
{
    struct termios2 t;
    if (ioctl(fd, K_TCGETS2, &t) < 0) {
        LOGE("uart: TCGETS2: %s", strerror(errno));
        return -1;
    }
    t.c_iflag = 0;
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cflag = CS8 | CREAD | CLOCAL | BOTHER | (hw_flow ? CRTSCTS : 0);
    t.c_ispeed = baud;
    t.c_ospeed = baud;
    memset(t.c_cc, 0, sizeof(t.c_cc));
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (ioctl(fd, K_TCSETS2, &t) < 0) {
        LOGE("uart: TCSETS2 %u baud: %s", baud, strerror(errno));
        return -1;
    }
    return 0;
}

int uart_rts(int fd, int on)
{
    int bits = 0;
    if (ioctl(fd, K_TIOCMGET, &bits) < 0) {
        LOGE("uart: TIOCMGET: %s", strerror(errno));
        return -1;
    }
    if (on) {
        bits |= K_TIOCM_RTS;
    } else {
        bits &= ~K_TIOCM_RTS;
    }
    if (ioctl(fd, K_TIOCMSET, &bits) < 0) {
        LOGE("uart: TIOCMSET: %s", strerror(errno));
        return -1;
    }
    return 0;
}

int uart_drain(int fd)
{
    return ioctl(fd, K_TCSBRK, 1);   /* tcdrain() */
}

void uart_flush(int fd)
{
    (void)ioctl(fd, K_TCFLSH, 2);    /* tcflush(TCIOFLUSH) */
}

/* The fd is blocking (OpenHarmony's HCI host needs it so); a write that cannot make progress for
 * 3 s (controller holding CTS off) is reported instead of blocking for ever. */
int uart_write_all(int fd, const uint8_t *buf, size_t len)
{
    int flags = fcntl(fd, F_GETFL);
    int restore = 0;
    if (flags >= 0 && !(flags & O_NONBLOCK)) {
        restore = (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
    }
    int rc = 0;
    long long deadline = now_ms() + 3000;
    while (len > 0) {
        ssize_t w = write(fd, buf, len);
        if (w > 0) {
            buf += w;
            len -= (size_t)w;
            deadline = now_ms() + 3000;
            continue;
        }
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0 && errno != EAGAIN) {
            LOGE("uart: write: %s", strerror(errno));
            rc = -1;
            break;
        }
        long long left = deadline - now_ms();
        if (left <= 0) {
            LOGE("uart: write stuck (%zu bytes left): no CTS from the controller?", len);
            rc = -1;
            break;
        }
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        (void)poll(&p, 1, (int)left);
    }
    if (restore) {
        (void)fcntl(fd, F_SETFL, flags);
    }
    return rc;
}

int uart_read_exact(int fd, uint8_t *buf, size_t len, int timeout_ms)
{
    size_t got = 0;
    long long deadline = now_ms() + timeout_ms;
    while (got < len) {
        long long left = deadline - now_ms();
        if (left < 0) {
            left = 0;
        }
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, (int)left);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            LOGE("uart: poll: %s", strerror(errno));
            return -1;
        }
        if (r == 0) {
            return 0;
        }
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            LOGE("uart: read: %s", strerror(errno));
            return -1;
        }
        if (n == 0) {
            LOGE("uart: read returned 0 (port hung up?)");
            return -1;
        }
        got += (size_t)n;
    }
    return (int)len;
}
