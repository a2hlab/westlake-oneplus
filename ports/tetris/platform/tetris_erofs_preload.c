#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <unistd.h>

static void kmsg_write(const char *s)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)write(fd, s, strlen(s));
        close(fd);
    }
}

/*
 * Preloaded into OpenHarmony's stock /bin/init_early by tetris-init so
 * /dev/block/mapper/ohroot can be formatted as LZ4HC EROFS while keeping
 * fajita's stock init_early binary unmodified (its supportedFileSystems[]
 * table only accepts ext4/f2fs/overlay). Falls back automatically to ext4
 * if ohroot is an ext4 image, and clears LD_PRELOAD immediately after
 * mounting /usr so second-stage /bin/init runs with a clean environment.
 */
__attribute__((visibility("default")))
int mount(const char *source, const char *target, const char *fstype,
          unsigned long mountflags, const void *data)
{
    if (target && fstype && strcmp(target, "/usr") == 0 && strcmp(fstype, "ext4") == 0) {
        long rc = syscall(SYS_mount, source, target, "erofs", mountflags | MS_RDONLY, NULL);
        if (rc == 0) {
            unsetenv("LD_PRELOAD");
            kmsg_write("<6>tetris-oh: mounted /usr as erofs\n");
            return 0;
        }
        rc = syscall(SYS_mount, source, target, fstype, mountflags, data);
        if (rc == 0)
            unsetenv("LD_PRELOAD");
        return (int)rc;
    }
    return (int)syscall(SYS_mount, source, target, fstype, mountflags, data);
}
