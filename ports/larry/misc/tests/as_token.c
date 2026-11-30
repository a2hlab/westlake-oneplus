/*
 * as-token: run a command with the OpenHarmony access token of a system service.
 * Test tool for the root shell; not for the image.
 *
 * OH's services check the caller's access token (a number in the task, set by init when it
 * starts a service from a cfg; see /dev/access_token_id) for permissions such as
 * ohos.permission.VIBRATE or ohos.permission.SET_TIME.  A program started from the hdc shell
 * carries hdcd's token, which has neither.  The kernel lets root set the token of its own
 * task (init does exactly that between fork and exec), and it stays across exec: this sets
 * it to the token of the named service and runs the command.  Nothing persistent changes.
 *
 * usage: as-token SERVICE|TOKENID [-u UID[:GID[:GID...]]] COMMAND [ARGS...]
 *   SERVICE  a processName from /data/service/el0/access_token/nativetoken.json
 *            (foundation has VIBRATE, telephony has SET_TIME)
 *   -u       also drop to this uid, gid and further groups (numbers) before the command,
 *            e.g. 3034:3034, the way init starts a service with "uid" and "gid" in its cfg
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define ACCESS_TOKENID_GET_TOKENID _IOR('A', 1, unsigned long long)
#define ACCESS_TOKENID_SET_TOKENID _IOW('A', 2, unsigned long long)
#define TOKEN_DB "/data/service/el0/access_token/nativetoken.json"

/* the file is one JSON array of objects with "processName":"x" ... "tokenId":N */
static unsigned long long token_of(const char *service)
{
    FILE *f = fopen(TOKEN_DB, "r");
    if (f == NULL) {
        fprintf(stderr, "as-token: %s: %s\n", TOKEN_DB, strerror(errno));
        return 0;
    }
    static char text[512 * 1024];
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    char key[160];
    snprintf(key, sizeof(key), "\"processName\":\"%s\"", service);
    char *at = strstr(text, key);
    if (at == NULL) {
        return 0;
    }
    /* the object this key belongs to */
    char *begin = at;
    while (begin > text && *begin != '{') {
        begin--;
    }
    char *end = strchr(at, '}');
    char *id = strstr(begin, "\"tokenId\":");
    if (id == NULL || (end != NULL && id > end)) {
        return 0;
    }
    return strtoull(id + strlen("\"tokenId\":"), NULL, 10);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: as-token SERVICE|TOKENID [-u UID[:GID[:GID...]]] COMMAND [ARGS...]\n");
        return 2;
    }
    char *endp = NULL;
    unsigned long long token = strtoull(argv[1], &endp, 0);
    if (*endp != 0) {
        token = token_of(argv[1]);
        if (token == 0) {
            fprintf(stderr, "as-token: no token for service %s in %s\n", argv[1], TOKEN_DB);
            return 2;
        }
    }
    int arg = 2;
    long uid = -1;
    gid_t gids[8];
    int ngids = 0;
    if (strcmp(argv[arg], "-u") == 0 && argc > arg + 2) {
        uid = strtol(argv[arg + 1], &endp, 10);
        while (*endp == ':' && ngids < 8) {
            gids[ngids++] = (gid_t)strtol(endp + 1, &endp, 10);
        }
        if (ngids == 0) {
            gids[ngids++] = (gid_t)uid;
        }
        arg += 2;
    }
    int fd = open("/dev/access_token_id", O_RDWR);
    if (fd < 0 || ioctl(fd, ACCESS_TOKENID_SET_TOKENID, &token) != 0) {
        fprintf(stderr, "as-token: setting token %llu: %s\n", token, strerror(errno));
        return 1;
    }
    unsigned long long now = 0;
    ioctl(fd, ACCESS_TOKENID_GET_TOKENID, &now);
    close(fd);
    if (uid >= 0) {
        if (setgroups((size_t)ngids, gids) != 0 || setgid(gids[0]) != 0 || setuid((uid_t)uid) != 0) {
            fprintf(stderr, "as-token: uid %ld gid %d: %s\n", uid, (int)gids[0], strerror(errno));
            return 1;
        }
    }
    fprintf(stderr, "as-token: token %llu, uid %d, gid %d: %s\n", now, (int)getuid(), (int)getgid(), argv[arg]);
    execvp(argv[arg], argv + arg);
    fprintf(stderr, "as-token: %s: %s\n", argv[arg], strerror(errno));
    return 127;
}
