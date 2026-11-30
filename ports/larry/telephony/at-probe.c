// SPDX-License-Identifier: BSD-3-Clause
/*
 * at-probe: send AT commands to the modem's AT channel and print the answers.
 *
 *   at-probe [-d DEVICE] COMMAND...        e.g. at-probe AT 'AT+CPIN?' 'AT+CREG?'
 *
 * DEVICE defaults to /dev/at_mdm0 (G-Link channel "DS" of the modem).  Runs of eight or
 * more digits in an answer are printed as "#" marks: identity numbers (IMEI, IMSI, ICCID,
 * phone numbers) do not belong in logs.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void print_masked(const char *s)
{
	for (const char *p = s; *p;) {
		if (isdigit((unsigned char)*p)) {
			const char *q = p;
			while (isdigit((unsigned char)*q))
				q++;
			if (q - p >= 8) {
				for (; p < q; p++)
					putchar('#');
				continue;
			}
			for (; p < q; p++)
				putchar(*p);
			continue;
		}
		if (*p == '\r') {
			p++;
			continue;
		}
		putchar(*p++);
	}
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/at_mdm0";
	int i = 1, fd;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc > 2 && !strcmp(argv[1], "-d")) {
		dev = argv[2];
		i = 3;
	}
	/* Blocking: a write then waits until the modem has made room for it (a G-Link
	 * "intent"); a non-blocking write just fails with EBUSY.  Reads go through poll. */
	fd = open(dev, O_RDWR | O_NOCTTY);
	if (fd < 0) {
		printf("%s: %s\n", dev, strerror(errno));
		return 1;
	}
	alarm(60);
	for (; i < argc; i++) {
		char buf[4096];
		size_t have = 0;
		long long end = now_ms() + 5000;
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		while (poll(&pfd, 1, 0) > 0 && read(fd, buf, sizeof(buf)) > 0)	/* drop unsolicited leftovers */
			;
		snprintf(buf, sizeof(buf), "%s\r", argv[i]);
		if (write(fd, buf, strlen(buf)) < 0) {
			printf("> %s\nwrite: %s\n", argv[i], strerror(errno));
			continue;
		}
		printf("> %s\n", argv[i]);
		buf[0] = 0;
		while (now_ms() < end && have < sizeof(buf) - 1) {
			ssize_t n;
			if (poll(&pfd, 1, end - now_ms()) <= 0)
				break;
			n = read(fd, buf + have, sizeof(buf) - 1 - have);
			if (n <= 0)
				continue;
			have += n;
			buf[have] = 0;
			if (strstr(buf, "\r\nOK\r\n") || strstr(buf, "ERROR") || strstr(buf, "NO CARRIER"))
				break;
		}
		if (!have)
			printf("(no answer in 5 s)\n");
		else
			print_masked(buf);
	}
	close(fd);
	return 0;
}
