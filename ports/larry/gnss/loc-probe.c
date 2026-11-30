// SPDX-License-Identifier: BSD-3-Clause
/*
 * loc-probe: talk to the modem's QMI location service (LOC, service 0x10) directly.
 *   loc-probe lock            show the GNSS engine lock
 *   loc-probe unlock          set the engine lock to "none" (what Android does when
 *                             location is switched on); kept by the modem until it restarts
 *   loc-probe lockall         lock the engine again (location switched off)
 *   loc-probe run [SECONDS]   register for events, start a standalone session, count what
 *                             arrives (message ids only: positions are never printed)
 * Requests are answered twice: a response (accepted or not) and an indication with the
 * same message id carrying the status.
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

#define LOC_SERVICE 0x10
#define LOC_REG_EVENTS 0x0021
#define LOC_START 0x0022
#define LOC_STOP 0x0023
#define LOC_SET_ENGINE_LOCK 0x003a
#define LOC_GET_ENGINE_LOCK 0x003b
#define LOC_SET_NMEA_TYPES 0x003e
#define LOC_SET_OPERATION_MODE 0x004a

struct hdr { uint8_t type; uint16_t txn; uint16_t msg; uint16_t len; } __attribute__((packed));

static int sock;
static uint32_t node, port;
static uint16_t txn = 1;
static int counts[0x200];

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static size_t tlv(uint8_t *p, uint8_t type, const void *value, uint16_t len)
{
	p[0] = type;
	memcpy(p + 1, &len, 2);
	memcpy(p + 3, value, len);
	return 3 + len;
}

static const uint8_t *find(const uint8_t *msg, size_t len, uint8_t type, uint16_t *vlen)
{
	size_t off = sizeof(struct hdr);
	while (off + 3 <= len) {
		uint16_t l;
		memcpy(&l, msg + off + 1, 2);
		if (off + 3 + l > len)
			break;
		if (msg[off] == type) {
			*vlen = l;
			return msg + off + 3;
		}
		off += 3 + l;
	}
	return NULL;
}

/* Wait for one message; returns its length, 0 at the deadline. */
static ssize_t receive(uint8_t *buf, size_t size, long long deadline)
{
	struct pollfd pfd = { .fd = sock, .events = POLLIN };
	struct sockaddr_qrtr sq;
	socklen_t sl;
	ssize_t len;

	for (;;) {
		long long left = deadline - now_ms();
		if (left <= 0 || poll(&pfd, 1, left) <= 0)
			return 0;
		sl = sizeof(sq);
		len = recvfrom(sock, buf, size, 0, (void *)&sq, &sl);
		if (len >= (ssize_t)sizeof(struct hdr) && sq.sq_node == node && sq.sq_port == port)
			return len;
	}
}

/*
 * Send a request, wait for its response and (if accepted) for the indication with the
 * same id.  Returns the indication's status (TLV 1), -1 if refused, -2 if nothing came;
 * the indication is left in @ind.
 */
static int request(uint16_t msg, const uint8_t *body, size_t blen, uint8_t *ind, size_t *ilen, int want_ind)
{
	uint8_t out[512], in[4096];
	struct hdr *h = (void *)out;
	long long deadline = now_ms() + 5000;
	uint16_t vlen, mytxn = txn++;
	const uint8_t *v;
	ssize_t len;
	int accepted = 0;

	h->type = 0;
	h->txn = mytxn;
	h->msg = msg;
	h->len = blen;
	memcpy(out + sizeof(*h), body, blen);
	if (qrtr_sendto(sock, node, port, out, sizeof(*h) + blen) < 0) {
		printf("0x%04x: send failed: %s\n", msg, strerror(errno));
		return -2;
	}
	while ((len = receive(in, sizeof(in), deadline)) > 0) {
		const struct hdr *r = (void *)in;

		if (r->type == 2 && r->msg == msg && r->txn == mytxn) {
			uint16_t res[2] = { 1, 0 };
			v = find(in, len, 0x02, &vlen);
			if (v && vlen >= 4)
				memcpy(res, v, 4);
			if (res[0] != 0) {
				printf("0x%04x: refused, QMI error %u\n", msg, res[1]);
				return -1;
			}
			if (!want_ind)
				return 0;
			accepted = 1;
		} else if (r->type == 4 && r->msg == msg && accepted) {
			uint32_t status = 0xffff;
			v = find(in, len, 0x01, &vlen);
			if (v && vlen >= 4)
				memcpy(&status, v, 4);
			if (ind) {
				memcpy(ind, in, len);
				*ilen = len;
			}
			return status;
		} else if (r->type == 4 && r->msg < 0x200) {
			counts[r->msg]++;
		}
	}
	printf("0x%04x: %s\n", msg, accepted ? "accepted, but no indication in 5 s" : "no response in 5 s");
	return -2;
}

static int find_service(void)
{
	uint8_t buf[256];
	struct sockaddr_qrtr sq;
	struct qrtr_packet pkt;
	struct pollfd pfd = { .fd = sock, .events = POLLIN };
	socklen_t sl;
	ssize_t len;

	if (qrtr_new_lookup(sock, LOC_SERVICE, 0, 0) < 0)
		return -1;
	while (poll(&pfd, 1, 3000) > 0) {
		sl = sizeof(sq);
		len = recvfrom(sock, buf, sizeof(buf), 0, (void *)&sq, &sl);
		if (len <= 0 || qrtr_decode(&pkt, buf, len, &sq) < 0)
			continue;
		if (pkt.type != QRTR_TYPE_NEW_SERVER)
			continue;
		if (!pkt.service && !pkt.node && !pkt.port)
			break;				/* end of the list */
		if (pkt.service == LOC_SERVICE && !port) {
			node = pkt.node;
			port = pkt.port;
			printf("LOC service version %u instance %u at %u:%u\n", pkt.version, pkt.instance, node, port);
		}
	}
	return port ? 0 : -1;
}

static void show_lock(void)
{
	static const char *names[] = { "?", "none", "position requests from the phone locked", "network-initiated locked", "all locked" };
	uint8_t ind[4096];
	size_t ilen = 0;
	uint16_t vlen;
	const uint8_t *v;
	uint32_t lock = 0;
	int status = request(LOC_GET_ENGINE_LOCK, NULL, 0, ind, &ilen, 1);

	if (status < 0)
		return;
	v = find(ind, ilen, 0x10, &vlen);
	if (v && vlen >= 4)
		memcpy(&lock, v, 4);
	for (size_t off = sizeof(struct hdr); off + 3 <= ilen; ) {	/* the answer's fields, raw */
		uint16_t l;
		memcpy(&l, ind + off + 1, 2);
		printf("  TLV 0x%02x, %u bytes:", ind[off], l);
		for (uint16_t k = 0; k < l && k < 16 && off + 3 + k < ilen; k++)
			printf(" %02x", ind[off + 3 + k]);
		printf("\n");
		off += 3 + l;
	}
	printf("engine lock: status %d, lock type %u (%s)\n", status, lock, lock < 5 ? names[lock] : "?");
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "lock";
	uint8_t body[128], in[4096];
	size_t n;
	uint32_t u32;
	uint64_t u64;
	uint8_t u8;
	int status, i;

	setvbuf(stdout, NULL, _IOLBF, 0);
	sock = qrtr_open(0);
	if (sock < 0 || find_service() < 0) {
		printf("no QMI LOC service (is the modem running?)\n");
		return 1;
	}

	if (!strcmp(cmd, "lock")) {
		show_lock();
	} else if (!strcmp(cmd, "unlock") || !strcmp(cmd, "lockall")) {
		show_lock();
		u32 = cmd[0] == 'u' ? 1 : 4;		/* eQMI_LOC_LOCK_NONE, eQMI_LOC_LOCK_ALL */
		n = tlv(body, 0x01, &u32, 4);
		status = request(LOC_SET_ENGINE_LOCK, body, n, NULL, NULL, 1);
		printf("set engine lock type %u: status %d\n", u32, status);
		show_lock();
	} else if (!strcmp(cmd, "run")) {
		int seconds = argc > 2 ? atoi(argv[2]) : 30;
		long long end;
		ssize_t len;

		u64 = (1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 7) | (1ull << 8);	/* position, SV info, NMEA, engine state, fix session state */
		n = tlv(body, 0x01, &u64, 8);
		printf("register events: %d\n", request(LOC_REG_EVENTS, body, n, NULL, NULL, 0));
		u32 = 0x1ff;
		n = tlv(body, 0x01, &u32, 4);
		printf("NMEA types: status %d\n", request(LOC_SET_NMEA_TYPES, body, n, NULL, NULL, 1));
		u32 = 4;				/* standalone */
		n = tlv(body, 0x01, &u32, 4);
		printf("operation mode standalone: status %d\n", request(LOC_SET_OPERATION_MODE, body, n, NULL, NULL, 1));
		u8 = 1;
		n = tlv(body, 0x01, &u8, 1);		/* session id */
		u32 = 1;
		n += tlv(body + n, 0x10, &u32, 4);	/* periodic fixes */
		u32 = 1;
		n += tlv(body + n, 0x12, &u32, 4);	/* intermediate reports on */
		u32 = 1000;
		n += tlv(body + n, 0x13, &u32, 4);	/* every second */
		status = request(LOC_START, body, n, NULL, NULL, 0);
		printf("start: %d\n", status);
		end = now_ms() + seconds * 1000LL;
		while ((len = receive(in, sizeof(in), end)) > 0) {
			const struct hdr *r = (void *)in;
			if (r->type == 4 && r->msg < 0x200) {
				if (!counts[r->msg]++)
					printf("[%lld s] first indication 0x%04x (%zd bytes)\n",
					       (now_ms() - (end - seconds * 1000LL)) / 1000, r->msg, len);
				if (r->msg == 0x0024 || r->msg == 0x002b || r->msg == 0x002c) {
					/* position report / engine state / fix session state: the state only.
					 * Session status: 0 success, 1 in progress, 2 general failure, 3 timeout,
					 * 4 user end, 5 bad parameter, 6 phone offline, 7 engine locked */
					static uint32_t last[0x30] = { [0 ... 0x2f] = 0xffffffff };
					uint32_t st = 0xffff;
					uint16_t vl;
					const uint8_t *v = find(in, len, 0x01, &vl);
					if (v && vl >= 4)
						memcpy(&st, v, 4);
					if (st != last[r->msg]) {
						last[r->msg] = st;
						printf("[%lld s] 0x%04x state %u\n",
						       (now_ms() - (end - seconds * 1000LL)) / 1000, r->msg, st);
					}
				}
			}
		}
		u8 = 1;
		n = tlv(body, 0x01, &u8, 1);
		printf("stop: %d\n", request(LOC_STOP, body, n, NULL, NULL, 0));
		printf("indications:");
		for (i = 0; i < 0x200; i++)
			if (counts[i])
				printf(" 0x%04x x%d", i, counts[i]);
		printf("\n");
	} else {
		printf("usage: loc-probe lock | unlock | lockall | run [SECONDS]\n");
		return 1;
	}
	return 0;
}
