/* Run a command as another user: are the device nodes and files that the GPU
 * stack needs usable by the account a system service runs under, not just by
 * root?
 *
 *   as_user UID GID[,GID...] command [args...]
 *
 * The first GID becomes the group, all of them the supplementary groups.
 */
#define _GNU_SOURCE
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s UID GID[,GID...] command [args...]\n", argv[0]);
        return 2;
    }
    gid_t groups[32];
    int n = 0;
    char *list = strdup(argv[2]);
    for (char *t = strtok(list, ","); t && n < 32; t = strtok(NULL, ","))
        groups[n++] = (gid_t)atoi(t);
    uid_t uid = (uid_t)atoi(argv[1]);
    if (!n || setgroups((size_t)n, groups) || setgid(groups[0]) || setuid(uid)) {
        perror("as_user: cannot change identity");
        return 1;
    }
    printf("as_user: uid %d gid %d, %d supplementary groups\n", (int)getuid(), (int)getgid(), n);
    fflush(stdout);
    execvp(argv[3], argv + 3);
    perror(argv[3]);
    return 1;
}
