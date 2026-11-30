/* See camd_client.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "camd_client.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

struct camd_client {
    int fd;
    struct camd_events events;
    void *ctx;
    pthread_t reader;
    pthread_mutex_t call_lock;      /* one request at a time */
    pthread_mutex_t lock;           /* the fields below, and sending */
    pthread_cond_t answered;
    uint32_t seq;
    int alive, have_answer;
    int32_t status;
    size_t answer_size;
    char answer[CAMD_MAX_PAYLOAD];
};

static void *reader(void *arg)
{
    struct camd_client *c = arg;
    for (;;) {
        struct {
            struct camd_head head;
            char payload[CAMD_MAX_PAYLOAD];
        } packet;
        union {
            char space[CMSG_SPACE(sizeof(int))];
            struct cmsghdr align;
        } control;
        struct iovec iov = {.iov_base = &packet, .iov_len = sizeof(packet)};
        struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.space, .msg_controllen = sizeof(control.space)};
        ssize_t n = recvmsg(c->fd, &msg, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        int fd = -1;
        struct cmsghdr *m = n > 0 ? CMSG_FIRSTHDR(&msg) : NULL;     /* the daemon attaches at most one descriptor */
        if (m && m->cmsg_level == SOL_SOCKET && m->cmsg_type == SCM_RIGHTS && m->cmsg_len >= CMSG_LEN(sizeof(int))) {
            memcpy(&fd, CMSG_DATA(m), sizeof(int));
        }
        if (n < (ssize_t)sizeof(packet.head) || packet.head.size != (size_t)n - sizeof(packet.head)) {
            if (fd >= 0) {
                close(fd);
            }
            break;      /* closed, or not our daemon */
        }
        const void *p = packet.payload;
        size_t size = packet.head.size;
        switch (packet.head.type) {
        case CAMD_REPLY:
            pthread_mutex_lock(&c->lock);
            if (packet.head.seq == c->seq) {        /* an answer nobody waits for any more is dropped */
                c->status = packet.head.status;
                c->answer_size = size;
                memcpy(c->answer, p, size);
                c->have_answer = 1;
                pthread_cond_broadcast(&c->answered);
            }
            pthread_mutex_unlock(&c->lock);
            break;
        case CAMD_BUFFER:
            if (size >= sizeof(struct camd_buffer) && fd >= 0 && c->events.buffer) {
                c->events.buffer(c->ctx, p, fd);
                fd = -1;
            }
            break;
        case CAMD_FRAME:
            if (size >= sizeof(struct camd_frame) && c->events.frame) {
                c->events.frame(c->ctx, p);
            }
            break;
        case CAMD_RESULT:
            if (size >= sizeof(struct camd_result) && c->events.result) {
                c->events.result(c->ctx, p);
            }
            break;
        case CAMD_SHUTTER:
            if (size >= sizeof(struct camd_shutter) && c->events.shutter) {
                c->events.shutter(c->ctx, p);
            }
            break;
        case CAMD_ERROR:
            if (size >= sizeof(struct camd_error) && c->events.error) {
                c->events.error(c->ctx, p);
            }
            break;
        default:
            break;
        }
        if (fd >= 0) {
            close(fd);
        }
    }
    pthread_mutex_lock(&c->lock);
    c->alive = 0;
    pthread_cond_broadcast(&c->answered);
    pthread_mutex_unlock(&c->lock);
    if (c->events.gone) {
        c->events.gone(c->ctx);
    }
    return NULL;
}

struct camd_client *camd_connect(const char *name, const struct camd_events *events, void *ctx)
{
    name = name ? name : CAMD_SOCKET;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    size_t len = strlen(name);
    if (len + 1 > sizeof(addr.sun_path) - 1) {
        return NULL;
    }
    memcpy(addr.sun_path + 1, name, len);
    struct camd_client *c = calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    c->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (c->fd < 0 || connect(c->fd, (struct sockaddr *)&addr, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len))) {
        if (c->fd >= 0) {
            close(c->fd);
        }
        free(c);
        return NULL;
    }
    if (events) {
        c->events = *events;
    }
    c->ctx = ctx;
    c->alive = 1;
    pthread_mutex_init(&c->call_lock, NULL);
    pthread_mutex_init(&c->lock, NULL);
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&c->answered, &attr);
    pthread_condattr_destroy(&attr);
    if (pthread_create(&c->reader, NULL, reader, c)) {
        close(c->fd);
        free(c);
        return NULL;
    }
    return c;
}

/* Lock held. */
static int send_locked(struct camd_client *c, uint32_t type, uint32_t seq, const void *payload, size_t size)
{
    struct {
        struct camd_head head;
        char payload[CAMD_MAX_PAYLOAD];
    } packet;
    if (size > sizeof(packet.payload)) {
        return -EMSGSIZE;
    }
    if (!c->alive) {
        return -EPIPE;
    }
    packet.head = (struct camd_head){.type = type, .seq = seq, .size = (uint32_t)size};
    if (size) {
        memcpy(packet.payload, payload, size);
    }
    ssize_t n;
    do {
        n = send(c->fd, &packet, sizeof(packet.head) + size, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n < 0 ? -EPIPE : 0;
}

int camd_post(struct camd_client *c, uint32_t type, const void *message, size_t size)
{
    pthread_mutex_lock(&c->lock);
    int rc = send_locked(c, type, 0, message, size);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int camd_call(struct camd_client *c, uint32_t type, const void *request, size_t request_size, void *answer,
              size_t answer_size, int timeout_ms)
{
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += timeout_ms / 1000;
    until.tv_nsec += (long)(timeout_ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&c->call_lock);
    pthread_mutex_lock(&c->lock);
    c->have_answer = 0;
    int rc = send_locked(c, type, ++c->seq, request, request_size);
    while (!rc && !c->have_answer) {
        if (!c->alive) {
            rc = -EPIPE;
        } else if (pthread_cond_timedwait(&c->answered, &c->lock, &until)) {
            rc = c->have_answer ? 0 : -ETIMEDOUT;
            break;
        }
    }
    if (!rc) {
        rc = c->status;
        if (answer && answer_size) {
            size_t n = c->answer_size < answer_size ? c->answer_size : answer_size;
            memset(answer, 0, answer_size);
            memcpy(answer, c->answer, n);
        }
    } else {
        c->seq++;       /* an answer that still arrives belongs to nobody */
    }
    pthread_mutex_unlock(&c->lock);
    pthread_mutex_unlock(&c->call_lock);
    return rc;
}

int camd_alive(struct camd_client *c)
{
    pthread_mutex_lock(&c->lock);
    int alive = c->alive;
    pthread_mutex_unlock(&c->lock);
    return alive;
}

void camd_disconnect(struct camd_client *c)
{
    if (!c) {
        return;
    }
    shutdown(c->fd, SHUT_RDWR);
    pthread_join(c->reader, NULL);
    close(c->fd);
    pthread_cond_destroy(&c->answered);
    pthread_mutex_destroy(&c->lock);
    pthread_mutex_destroy(&c->call_lock);
    free(c);
}
