/* Early N30 bring-up: report a heartbeat over the physical USB-C port.
 * This init runs from RAM and opens no storage devices. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <unistd.h>

#define UDC "4e00000.dwc3"
#define GADGET "/config/usb_gadget/larry"
#define BANNER "Westlake N30 early-boot probe"

static _Noreturn void fail(const char *operation)
{
    perror(operation);
    /* PID 1 exiting would panic the kernel. Leave pstore time to capture errors. */
    for (;;) pause();
}

static void directory(const char *path)
{
    if (mkdir(path, 0755) && errno != EEXIST) fail(path);
}

static void attribute(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) fail(path);
    if (write(fd, value, strlen(value)) != (ssize_t)strlen(value)) fail(path);
    close(fd);
}

static void mount_fs(const char *type, const char *path, unsigned long flags)
{
    directory(path);
    if (mount(type, path, type, flags, NULL)) fail(path);
}

int main(int argc, char **argv)
{
    struct utsname kernel;
    if (uname(&kernel)) return 1;
    if (argc == 2 && !strcmp(argv[1], "--identify")) {
        printf("%s; %s %s\n", BANNER, kernel.machine, kernel.release);
        return 0;
    }
    if (getpid() != 1) return 2;

    /* Return to fastboot so the host can restore the captured boot partition
     * even when USB serial fails. Start before any hardware-dependent work. */
    pid_t timer = fork();
    if (timer <= 0) {
        if (timer == 0) sleep(90);
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "bootloader");
        fail("reboot to bootloader");
    }

    /* The shipping larry kernel has CONFIG_DEVTMPFS disabled. */
    mount_fs("tmpfs", "/dev", MS_NOSUID);
    if (mknod("/dev/kmsg", S_IFCHR | 0600, makedev(1, 11))) fail("/dev/kmsg");
    int log = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (log < 0 || dup2(log, STDERR_FILENO) < 0) fail("open kernel log");
    dprintf(STDERR_FILENO, "<6>%s: starting on %s\n", BANNER, kernel.release);
    mount_fs("sysfs", "/sys", MS_NOSUID | MS_NODEV | MS_NOEXEC);
    mount_fs("configfs", "/config", MS_NOSUID | MS_NODEV | MS_NOEXEC);

    directory(GADGET);
    /* Linux Foundation multifunction composite gadget, serial ACM only. */
    attribute(GADGET "/idVendor", "0x1d6b");
    attribute(GADGET "/idProduct", "0x0104");
    directory(GADGET "/strings/0x409");
    attribute(GADGET "/strings/0x409/product", BANNER);
    directory(GADGET "/configs/c.1");
    directory(GADGET "/functions/acm.usb0");
    if (symlink(GADGET "/functions/acm.usb0", GADGET "/configs/c.1/acm.usb0"))
        fail("link ACM function");
    /* The vendor kernel also registers dummy_udc.0. Binding it would never
     * enumerate on the host. Allow time for the physical controller to probe. */
    for (int i = 0; i < 60 && access("/sys/class/udc/" UDC, F_OK); i++)
        sleep(1);
    attribute(GADGET "/UDC", UDC);
    unsigned int major_num, minor_num;
    FILE *dev = fopen("/sys/class/tty/ttyGS0/dev", "r");
    if (!dev || fscanf(dev, "%u:%u", &major_num, &minor_num) != 2)
        fail("read ttyGS0 device number");
    fclose(dev);
    if (mknod("/dev/ttyGS0", S_IFCHR | 0600, makedev(major_num, minor_num)))
        fail("create ttyGS0");
    dprintf(STDERR_FILENO, "<6>%s: USB serial function bound\n", BANNER);
    for (;;) {
        int line = open("/dev/ttyGS0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
        if (line >= 0) {
            dprintf(line, "%s | %s | %s\r\n", BANNER, kernel.machine, kernel.release);
            close(line);
        }
        sleep(2);
    }
}
