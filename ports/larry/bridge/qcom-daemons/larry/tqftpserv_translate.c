/*
 * Copyright (c) 2019, Linaro Ltd.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 * this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 * this list of conditions and the following disclaimer in the documentation
 * and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its contributors
 * may be used to endorse or promote products derived from this software without
 * specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
#include <sys/stat.h>
#include <sys/types.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "translate.h"

/*
 * N30 (larry): replaces tqftpserv/translate.c.
 *
 * The modem names files relative to the tree Android keeps in /vendor/rfs/msm/mpss.
 * Read-only names go to the phone's own partitions, which OpenHarmony mounts under
 * /vendor/android (vendor/bin/larry-mounts.sh).  Writable ones go to OpenHarmony's data
 * partition: on Android they live in the persist partition, which is left untouched here
 * (on this phone it holds nothing there but the server's own check files).
 */
#define RW_ROOT "/data/vendor/rfs/mpss"

static const struct {
	const char *prefix;
	const char *dir;
	int writable;
} roots[] = {
	{ "/readonly/firmware/", "/vendor/android/vendor/firmware_mnt/", 0 },
	{ "/readonly/vendor/firmware/", "/vendor/android/vendor/firmware/", 0 },
	{ "/readwrite/", RW_ROOT "/readwrite/", 1 },
	{ "/shared/", RW_ROOT "/shared/", 1 },
	{ "/hlos/", RW_ROOT "/hlos/", 1 },
	{ "/ramdumps/", RW_ROOT "/ramdumps/", 1 },
};

/* create the directories leading to path (which is below a writable root) */
static void make_parents(char *path)
{
	char *p;

	for (p = path + 1; (p = strchr(p, '/')) != NULL; p++) {
		*p = '\0';
		if (mkdir(path, 0770) < 0 && errno != EEXIST)
			warn("failed to create %s", path);
		*p = '/';
	}
}

/**
 * translate_open() - open the file a client asked for
 * @path:	the name in the request
 * @flags:	flags for open(2); ignored for the read-only trees
 *
 * Return: opened fd on success, -1 otherwise
 */
int translate_open(const char *path, int flags)
{
	char file[PATH_MAX];
	size_t i;
	int fd;

	if (strstr(path, "/../") || !strncmp(path, "../", 3)) {
		fprintf(stderr, "path %s leaves its tree, rejecting\n", path);
		errno = EACCES;
		return -1;
	}
	for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
		size_t n = strlen(roots[i].prefix);

		if (strncmp(path, roots[i].prefix, n))
			continue;
		if (snprintf(file, sizeof(file), "%s%s", roots[i].dir, path + n) >= (int)sizeof(file)) {
			errno = ENAMETOOLONG;
			return -1;
		}
		if (!roots[i].writable)
			return open(file, O_RDONLY);
		if (flags & O_CREAT)
			make_parents(file);
		fd = open(file, flags, 0660);
		if (fd < 0 && errno != ENOENT)
			warn("failed to open %s", file);
		return fd;
	}
	fprintf(stderr, "invalid path %s, rejecting\n", path);
	errno = ENOENT;
	return -1;
}
