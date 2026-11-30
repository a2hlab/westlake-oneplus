/*
 * The client's end of the camera daemon's socket (proto/camd_proto.h): connect, ask and
 * wait for the answer, and be told about what arrives in between.  Plain C with nothing
 * but libc and pthreads, so the OpenHarmony driver library and the test program share it.
 */
#ifndef LARRY_CAMD_CLIENT_H
#define LARRY_CAMD_CLIENT_H

#include <stddef.h>
#include "camd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

struct camd_client;

/* Called on the connection's own thread, one at a time, in the order of arrival.  They
 * may call camd_post() but not camd_call(): the answer could not be read. */
struct camd_events {
    void (*buffer)(void *ctx, const struct camd_buffer *b, int fd);     /* fd is now the callee's */
    void (*frame)(void *ctx, const struct camd_frame *f);
    void (*result)(void *ctx, const struct camd_result *r);
    void (*shutter)(void *ctx, const struct camd_shutter *s);
    void (*error)(void *ctx, const struct camd_error *e);
    void (*gone)(void *ctx);            /* the daemon closed the connection or died */
};

/* name: the socket's name, NULL for the usual one.  NULL when nobody listens there. */
struct camd_client *camd_connect(const char *name, const struct camd_events *events, void *ctx);

/* Sends a request and waits for its reply.  Returns the daemon's status (0 or a negative
 * errno value), -ETIMEDOUT, or -EPIPE when the connection is gone.  Up to answer_size
 * bytes of the reply are copied to answer. */
int camd_call(struct camd_client *c, uint32_t type, const void *request, size_t request_size, void *answer,
              size_t answer_size, int timeout_ms);

/* Sends a message that has no reply. */
int camd_post(struct camd_client *c, uint32_t type, const void *message, size_t size);

int camd_alive(struct camd_client *c);
void camd_disconnect(struct camd_client *c);

#ifdef __cplusplus
}
#endif

#endif
