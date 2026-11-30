// SPDX-License-Identifier: BSD-3-Clause
/*
 * qmi-probe: send one raw QMI request to a service of the modem (over QRTR) and print the
 * answer's TLVs in hex.  For looking around; knows nothing about the messages.
 *
 *   qmi-probe SERVICE MESSAGE [TYPE:HEXBYTES ...] [-w SECONDS]
 *   e.g. qmi-probe 2 0x2d            DMS, get operating mode
 *        qmi-probe 11 0x2f           UIM, get card status
 *   -w SECONDS  afterwards print indications of that service for a while
 *
 * Values longer than 24 bytes are cut (and say so): card and subscriber identities are
 * long, state fields are short.
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <libqrtr.h>

struct hdr { uint8_t type; uint16_t txn; uint16_t msg; uint16_t len; } __attribute__((packed));

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void show(const uint8_t *buf, size_t len)
{
	const struct hdr *h = (const void *)buf;
	size_t off = sizeof(*h);

	printf("%s 0x%04x, %u bytes\n", h->type == 2 ? "response" : h->type == 4 ? "indication" : "message",
	       h->msg, h->len);
	while (off + 3 <= len) {
		uint16_t l;
		memcpy(&l, buf + off + 1, 2);
		printf("  TLV 0x%02x, %u bytes:", buf[off], l);
		for (size_t i = 0; i < l && off + 3 + i < len; i++) {
			if (i == 24) {
				printf(" ... (cut)");
				break;
			}
			printf(" %02x", buf[off + 3 + i]);
		}
		printf("\n");
		off += 3 + l;
	}
}

int main(int argc, char **argv)
{
	uint8_t buf[8192], out[1024];
	struct hdr *h = (void *)out;
	struct sockaddr_qrtr sq;
	struct qrtr_packet pkt;
	struct pollfd pfd;
	socklen_t sl;
	ssize_t len;
	uint32_t service, node = 0, port = 0;
	size_t n = sizeof(*h);
	int sock, wait = 0, found = 0;
	long long end;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 3) {
		printf("usage: qmi-probe SERVICE MESSAGE [TYPE:HEXBYTES ...] [-w SECONDS]\n");
		return 2;
	}
	service = strtoul(argv[1], NULL, 0);
	for (int i = 3; i < argc; i++) {
		char *colon = strchr(argv[i], ':');
		uint16_t l = 0;
		size_t at;

		if (!strcmp(argv[i], "-w") && i + 1 < argc) {
			wait = atoi(argv[++i]);
			continue;
		}
		if (!colon)
			continue;
		out[n] = strtoul(argv[i], NULL, 0);
		at = n + 1;
		n += 3;
		for (const char *p = colon + 1; p[0] && p[1] && n < sizeof(out); p += 2) {
			char two[3] = { p[0], p[1], 0 };
			out[n++] = strtoul(two, NULL, 16);
			l++;
		}
		memcpy(out + at, &l, 2);
	}
	h->type = 0; h->txn = 1; h->msg = strtoul(argv[2], NULL, 0); h->len = n - sizeof(*h);

	sock = qrtr_open(0);
	if (sock < 0 || qrtr_new_lookup(sock, service, 0, 0) < 0)
		return 1;
	pfd.fd = sock; pfd.events = POLLIN;
	while (poll(&pfd, 1, 2000) > 0) {
		sl = sizeof(sq);
		len = recvfrom(sock, buf, sizeof(buf), 0, (void *)&sq, &sl);
		if (len <= 0 || qrtr_decode(&pkt, buf, len, &sq) < 0 || pkt.type != QRTR_TYPE_NEW_SERVER)
			continue;
		if (!pkt.service && !pkt.node && !pkt.port)
			break;
		if (pkt.service == service && !found) { node = pkt.node; port = pkt.port; found = 1; }
	}
	if (!found) {
		printf("no QMI service %u\n", service);
		return 1;
	}
	if (qrtr_sendto(sock, node, port, out, n) < 0) {
		perror("send");
		return 1;
	}
	end = now_ms() + 5000;
	found = 0;
	while (now_ms() < end) {
		if (poll(&pfd, 1, end - now_ms()) <= 0)
			break;
		sl = sizeof(sq);
		len = recvfrom(sock, buf, sizeof(buf), 0, (void *)&sq, &sl);
		if (len < (ssize_t)sizeof(*h) || sq.sq_node != node || sq.sq_port != port)
			continue;
		show(buf, len);
		if (buf[0] == 2) {
			found = 1;
			if (!wait)
				break;
			end = now_ms() + wait * 1000LL;
		}
	}
	if (!found)
		printf("no response in 5 s\n");
	return !found;
}
