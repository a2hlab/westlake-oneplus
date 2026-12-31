/*
 * Client end of the dodge-camd abstract UNIX socket (proto/camd_proto.h).
 * Plain C using only libc and pthreads so the OpenHarmony VDI and camd-test
 * share the same transport implementation.
 */
#ifndef DODGE_CAMD_CLIENT_H
#define DODGE_CAMD_CLIENT_H

#include <stddef.h>
#include "camd_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

struct camd_client;

struct camd_events {
    void (*buffer)(void *ctx, const struct camd_buffer *b, int fd);
    void (*frame)(void *ctx, const struct camd_frame *f);
    void (*result)(void *ctx, const struct camd_result *r);
    void (*shutter)(void *ctx, const struct camd_shutter *s);
    void (*error)(void *ctx, const struct camd_error *e);
    void (*gone)(void *ctx);
};

struct camd_client *camd_connect(const char *name, const struct camd_events *events, void *ctx);

int camd_call(struct camd_client *c, uint32_t type, const void *request, size_t request_size, void *answer,
              size_t answer_size, int timeout_ms);

int camd_post(struct camd_client *c, uint32_t type, const void *message, size_t size);

int camd_alive(struct camd_client *c);
void camd_disconnect(struct camd_client *c);

#ifdef __cplusplus
}
#endif

#endif
