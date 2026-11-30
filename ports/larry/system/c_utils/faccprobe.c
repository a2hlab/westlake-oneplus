/*
 * faccprobe [PATH]: does this kernel have the faccessat2 system call, and what does the C
 * library's faccessat() make of AT_SYMLINK_NOFOLLOW without it?
 *
 * Linux has faccessat2 since 5.8.  On an older kernel the C library can serve faccessat()
 * without a flag and with AT_EACCESS, and nothing else: with AT_SYMLINK_NOFOLLOW it returns
 * EINVAL, for a name that exists as for one that does not.  The last line shows the lookup
 * that says the same on every kernel (remove-without-faccessat2.patch).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/data";
    long r = syscall(439 /* faccessat2 */, AT_FDCWD, path, F_OK, AT_SYMLINK_NOFOLLOW);
    printf("faccessat2 system call: %ld (%s)\n", r, r ? strerror(errno) : "ok");
    errno = 0;
    int a = faccessat(AT_FDCWD, path, F_OK, AT_SYMLINK_NOFOLLOW);
    printf("faccessat(%s, F_OK, AT_SYMLINK_NOFOLLOW): %d (%s)\n", path, a, a ? strerror(errno) : "ok");
    errno = 0;
    a = faccessat(AT_FDCWD, path, F_OK, 0);
    printf("faccessat(%s, F_OK, 0): %d (%s)\n", path, a, a ? strerror(errno) : "ok");
    struct stat st;
    errno = 0;
    a = fstatat(AT_FDCWD, path, &st, AT_SYMLINK_NOFOLLOW);
    printf("fstatat(%s, AT_SYMLINK_NOFOLLOW): %d (%s)\n", path, a, a ? strerror(errno) : "ok");
    return 0;
}
