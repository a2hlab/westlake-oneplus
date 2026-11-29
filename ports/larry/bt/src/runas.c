/*
 * runas: start a program the way init starts a service with "uid", "gid" and "caps" in its .cfg
 * (test helper: lets a root shell run blue_host as uid blue_host before the service exists).
 *
 *   runas UID GID[,GID...] CAPS program [args...]
 *   CAPS: comma separated capability numbers, or "-" for none (CAP_NET_ADMIN is 12)
 */
#include <errno.h>
#include <grp.h>
#include <linux/capability.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s UID GID[,GID...] CAPS|- program [args...]\n", argv[0]);
        return 2;
    }
    uid_t uid = (uid_t)atoi(argv[1]);
    gid_t gids[16];
    int ngids = 0;
    char *save = NULL;
    for (char *t = strtok_r(argv[2], ",", &save); t != NULL && ngids < 16; t = strtok_r(NULL, ",", &save)) {
        gids[ngids++] = (gid_t)atoi(t);
    }
    unsigned long long caps = 0;
    if (strcmp(argv[3], "-") != 0) {
        for (char *t = strtok_r(argv[3], ",", &save); t != NULL; t = strtok_r(NULL, ",", &save)) {
            caps |= 1ull << atoi(t);
        }
    }
    if (ngids == 0 || setgroups((size_t)ngids, gids) != 0 || setgid(gids[0]) != 0) {
        perror("setgroups/setgid");
        return 1;
    }
    if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) != 0 || setuid(uid) != 0) {
        perror("keepcaps/setuid");
        return 1;
    }
    struct __user_cap_header_struct hdr = { _LINUX_CAPABILITY_VERSION_3, 0 };
    struct __user_cap_data_struct data[2];
    memset(data, 0, sizeof(data));
    data[0].effective = data[0].permitted = data[0].inheritable = (unsigned)(caps & 0xffffffffu);
    data[1].effective = data[1].permitted = data[1].inheritable = (unsigned)(caps >> 32);
    if (syscall(SYS_capset, &hdr, data) != 0) {
        perror("capset");
        return 1;
    }
    for (int c = 0; c < 64; c++) {
        if ((caps >> c) & 1) {
            if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, c, 0, 0) != 0) {
                perror("ambient");
                return 1;
            }
        }
    }
    execv(argv[4], argv + 4);
    perror(argv[4]);
    return 1;
}
