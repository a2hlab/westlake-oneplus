/*
 * asuser: run a command under another user and groups.  For trying an init service by
 * hand the way init will run it:
 *
 *   asuser UID GID[,GID...] COMMAND [ARGUMENT...]
 *
 * Numbers only.  The first group becomes the primary one.
 */
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: asuser UID GID[,GID...] COMMAND [ARGUMENT...]\n");
        return 2;
    }
    gid_t groups[16];
    int n = 0;
    char *s = argv[2];
    while (*s && n < 16) {
        groups[n++] = (gid_t)strtoul(s, &s, 10);
        if (*s == ',') {
            s++;
        }
    }
    if (n == 0 || setgroups((size_t)n, groups) || setgid(groups[0]) || setuid((uid_t)strtoul(argv[1], NULL, 10))) {
        perror("asuser");
        return 1;
    }
    execv(argv[3], argv + 3);
    perror(argv[3]);
    return 1;
}
