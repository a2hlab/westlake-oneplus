/*
 * rmtfs shared memory for Qualcomm downstream kernels (msm-5.4): replaces rmtfs/sharedmem.c.
 *
 * Mainline exposes the buffer the modem and rmtfs share as /dev/qcom_rmtfs_mem1; the
 * downstream kernel has the generic UIO driver drivers/uio/msm_sharedmem instead: a
 * /dev/uioN whose sysfs name is "rmtfs", with the physical address and size in
 * /sys/class/uio/uioN/maps/map0/{addr,size}.  The driver gives the modem access to the
 * memory when it probes; user space only has to mmap it.  No udev, no /dev/mem.
 */
#include <sys/mman.h>
#include <sys/types.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rmtfs.h"

#define UIO_CLASS "/sys/class/uio"
#define UIO_NAME  "rmtfs"

struct rmtfs_mem {
	uint64_t address;
	uint64_t size;
	void *base;
	int fd;
};

static int read_attr(const char *uio, const char *attr, char *buf, size_t len)
{
	char path[128];
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), UIO_CLASS "/%s/%s", uio, attr);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n <= 0)
		return -EIO;
	buf[n] = '\0';
	buf[strcspn(buf, "\n")] = '\0';
	return 0;
}

struct rmtfs_mem *rmtfs_mem_open(void)
{
	struct rmtfs_mem *rmem;
	char found[32] = "";
	char path[64];
	char buf[64];
	struct dirent *de;
	DIR *dir;

	dir = opendir(UIO_CLASS);
	if (!dir) {
		fprintf(stderr, "[RMTFS] no " UIO_CLASS ": %s\n", strerror(errno));
		return NULL;
	}
	while ((de = readdir(dir)) != NULL) {
		if (strncmp(de->d_name, "uio", 3) || strlen(de->d_name) >= sizeof(found))
			continue;
		if (!read_attr(de->d_name, "name", buf, sizeof(buf)) && !strcmp(buf, UIO_NAME)) {
			strcpy(found, de->d_name);
			break;
		}
	}
	closedir(dir);
	if (!found[0]) {
		fprintf(stderr, "[RMTFS] no uio device named \"" UIO_NAME "\"\n");
		return NULL;
	}

	rmem = calloc(1, sizeof(*rmem));
	if (!rmem)
		return NULL;
	if (read_attr(found, "maps/map0/addr", buf, sizeof(buf)) ||
	    !(rmem->address = strtoull(buf, NULL, 16)) ||
	    read_attr(found, "maps/map0/size", buf, sizeof(buf)) ||
	    !(rmem->size = strtoull(buf, NULL, 16))) {
		fprintf(stderr, "[RMTFS] cannot read address and size of %s\n", found);
		goto err;
	}

	snprintf(path, sizeof(path), "/dev/%s", found);
	rmem->fd = open(path, O_RDWR | O_CLOEXEC);
	if (rmem->fd < 0) {
		fprintf(stderr, "[RMTFS] failed to open %s: %s\n", path, strerror(errno));
		goto err;
	}
	rmem->base = mmap(NULL, rmem->size, PROT_READ | PROT_WRITE, MAP_SHARED, rmem->fd, 0);
	if (rmem->base == MAP_FAILED) {
		fprintf(stderr, "[RMTFS] failed to mmap %s: %s\n", path, strerror(errno));
		close(rmem->fd);
		goto err;
	}
	fprintf(stderr, "[RMTFS] shared memory %s: 0x%llx bytes at 0x%llx\n", path,
		(unsigned long long)rmem->size, (unsigned long long)rmem->address);
	return rmem;
err:
	free(rmem);
	return NULL;
}

int64_t rmtfs_mem_alloc(struct rmtfs_mem *rmem, size_t alloc_size)
{
	if (alloc_size > rmem->size) {
		fprintf(stderr, "[RMTFS] shared memory too small for a request of 0x%zx bytes (have 0x%llx)\n",
			alloc_size, (unsigned long long)rmem->size);
		return -EINVAL;
	}
	return rmem->address;
}

void rmtfs_mem_free(struct rmtfs_mem *rmem)
{
	(void)rmem;
}

static void *rmtfs_mem_ptr(struct rmtfs_mem *rmem, unsigned long phys_address, ssize_t len)
{
	uint64_t start = phys_address;
	uint64_t end = start + len;

	if (len < 0 || start < rmem->address || end > rmem->address + rmem->size)
		return NULL;
	return (char *)rmem->base + (phys_address - rmem->address);
}

ssize_t rmtfs_mem_read(struct rmtfs_mem *rmem, unsigned long phys_address, void *buf, ssize_t len)
{
	void *ptr = rmtfs_mem_ptr(rmem, phys_address, len);

	if (!ptr)
		return -EINVAL;
	memcpy(buf, ptr, len);
	return len;
}

ssize_t rmtfs_mem_write(struct rmtfs_mem *rmem, unsigned long phys_address, const void *buf, ssize_t len)
{
	void *ptr = rmtfs_mem_ptr(rmem, phys_address, len);

	if (!ptr)
		return -EINVAL;
	memcpy(ptr, buf, len);
	return len;
}

void rmtfs_mem_close(struct rmtfs_mem *rmem)
{
	munmap(rmem->base, rmem->size);
	close(rmem->fd);
	free(rmem);
}
