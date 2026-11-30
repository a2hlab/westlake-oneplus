/*
 * Modem start/stop for Qualcomm downstream kernels (msm-5.4): replaces rmtfs/rproc.c.
 *
 * Mainline starts the modem by writing "start" to its remoteproc state file.  Downstream,
 * a subsystem runs for as long as somebody holds its device open: opening
 * /dev/subsys_modem loads the firmware and boots the modem (the open returns when it is
 * up), the last close shuts it down.  With "-s", rmtfs is that somebody: the modem boots
 * as soon as its storage service is published and is shut down cleanly (it flushes its
 * file system through this daemon first) when rmtfs is asked to stop.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "rmtfs.h"

#define MODEM_DEV "/dev/subsys_modem"

static pthread_t start_thread;
static pthread_t stop_thread;
static int rproc_pipe[2];
static int modem_fd = -1;

int rproc_init(void)
{
	if (access(MODEM_DEV, R_OK) < 0) {
		fprintf(stderr, "[RMTFS] no " MODEM_DEV ": %s\n", strerror(errno));
		return -1;
	}
	if (pipe(rproc_pipe) < 0)
		return -1;
	return rproc_pipe[0];
}

static void *do_rproc_start(void *unused)
{
	int fd;

	(void)unused;
	fprintf(stderr, "[RMTFS] starting the modem\n");
	fd = open(MODEM_DEV, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "[RMTFS] modem did not start: %s\n", strerror(errno));
		return NULL;
	}
	modem_fd = fd;
	fprintf(stderr, "[RMTFS] modem is up\n");
	return NULL;
}

int rproc_start(void)
{
	pthread_attr_t attr;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	return pthread_create(&start_thread, &attr, do_rproc_start, NULL);
}

static void *do_rproc_stop(void *unused)
{
	(void)unused;
	if (modem_fd >= 0) {
		fprintf(stderr, "[RMTFS] stopping the modem\n");
		close(modem_fd);
		modem_fd = -1;
		fprintf(stderr, "[RMTFS] modem is down\n");
	}
	if (write(rproc_pipe[1], "Y", 1) != 1)
		fprintf(stderr, "[RMTFS] failed to signal the main loop\n");
	return NULL;
}

int rproc_stop(void)
{
	pthread_attr_t attr;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	return pthread_create(&stop_thread, &attr, do_rproc_stop, NULL);
}
