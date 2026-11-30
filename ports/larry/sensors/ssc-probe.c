// SPDX-License-Identifier: BSD-3-Clause
/*
 * ssc-probe: ask the Snapdragon Sensor Core (the sensor hub inside the audio DSP; QMI
 * service 400 on QRTR) which sensors it has, and optionally read one for a moment.
 *
 *   ssc-probe                 look up the usual sensor types, print how many of each exist
 *   ssc-probe types TYPE...   look up these data types instead
 *   ssc-probe read TYPE [HZ]  stream TYPE (e.g. accel) for 3 s and print a few samples
 *                             (HZ 0: an on-change request)
 * With SSC_UID=N in the environment the probe first drops to user and group N (to check
 * that an unprivileged service can reach the sensor hub); SSC_DEBUG=1 dumps raw answers.
 *
 * The protocol is QMI carrying protocol-buffer messages (sns_client.proto, sns_suid.proto,
 * sns_std_sensor.proto from Qualcomm's public sensor API); the few messages needed are
 * encoded and decoded by hand here.
 */
#include <errno.h>
#include <grp.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <libqrtr.h>

#define SNS_SERVICE 400
#define SNS_CLIENT_REQ 0x0020
#define SNS_CLIENT_REPORT_IND 0x0021
#define SNS_CLIENT_JUMBO_REPORT_IND 0x0022

#define MSGID_SUID_REQ 512
#define MSGID_SUID_EVENT 768
#define MSGID_STD_SENSOR_CONFIG 513
#define MSGID_ON_CHANGE_CONFIG 514
#define MSGID_STD_SENSOR_EVENT 1025

struct hdr { uint8_t type; uint16_t txn; uint16_t msg; uint16_t len; } __attribute__((packed));
struct suid { uint64_t low, high; };

static int sock;
static uint32_t node, port;
static uint16_t txn = 1;

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* protocol buffer writer */
struct pb { uint8_t buf[512]; size_t len; };
static void pb_varint(struct pb *p, uint64_t v) { do { uint8_t b = v & 0x7f; v >>= 7; p->buf[p->len++] = b | (v ? 0x80 : 0); } while (v); }
static void pb_key(struct pb *p, int field, int wire) { pb_varint(p, (uint64_t)field << 3 | wire); }
static void pb_bytes(struct pb *p, int field, const void *d, size_t n) { pb_key(p, field, 2); pb_varint(p, n); memcpy(p->buf + p->len, d, n); p->len += n; }
static void pb_fixed64(struct pb *p, int field, uint64_t v) { pb_key(p, field, 1); memcpy(p->buf + p->len, &v, 8); p->len += 8; }
static void pb_fixed32(struct pb *p, int field, uint32_t v) { pb_key(p, field, 5); memcpy(p->buf + p->len, &v, 4); p->len += 4; }
static void pb_uint(struct pb *p, int field, uint64_t v) { pb_key(p, field, 0); pb_varint(p, v); }

/* protocol buffer reader: next field of a message; returns 0 at the end */
struct field { int num, wire; uint64_t val; const uint8_t *data; size_t len; };
static int pb_next(const uint8_t **pp, const uint8_t *end, struct field *f)
{
	const uint8_t *p = *pp;
	uint64_t key = 0, v = 0;
	int shift = 0;

	if (p >= end)
		return 0;
	for (shift = 0; p < end; shift += 7) { key |= (uint64_t)(*p & 0x7f) << shift; if (!(*p++ & 0x80)) break; }
	f->num = key >> 3;
	f->wire = key & 7;
	f->data = NULL;
	f->len = 0;
	switch (f->wire) {
	case 0:
		for (shift = 0; p < end; shift += 7) { v |= (uint64_t)(*p & 0x7f) << shift; if (!(*p++ & 0x80)) break; }
		f->val = v;
		break;
	case 1:
		if (end - p < 8) return 0;
		memcpy(&f->val, p, 8); f->data = p; f->len = 8; p += 8;
		break;
	case 5:
		if (end - p < 4) return 0;
		f->val = 0; memcpy(&f->val, p, 4); f->data = p; f->len = 4; p += 4;
		break;
	case 2:
		for (shift = 0; p < end; shift += 7) { v |= (uint64_t)(*p & 0x7f) << shift; if (!(*p++ & 0x80)) break; }
		if ((uint64_t)(end - p) < v) return 0;
		f->data = p; f->len = v; p += v;
		break;
	default:
		return 0;
	}
	*pp = p;
	return 1;
}

/* sns_client_request_msg { suid, msg_id, susp_config, request { batching?, payload } } */
static int send_request(struct suid to, uint32_t msg_id, const uint8_t *payload, size_t plen)
{
	struct pb suid = { .len = 0 }, susp = { .len = 0 }, req = { .len = 0 }, m = { .len = 0 };
	uint8_t out[1024];
	struct hdr *h = (void *)out;
	uint16_t l16;
	size_t n = sizeof(*h);

	pb_fixed64(&suid, 1, to.low);
	pb_fixed64(&suid, 2, to.high);
	pb_uint(&susp, 1, 1);			/* client processor: APSS */
	pb_uint(&susp, 2, 0);			/* delivery: wake-up */
	if (plen)
		pb_bytes(&req, 2, payload, plen);
	pb_bytes(&m, 1, suid.buf, suid.len);
	pb_fixed32(&m, 2, msg_id);
	pb_bytes(&m, 3, susp.buf, susp.len);
	pb_bytes(&m, 4, req.buf, req.len);

	out[n++] = 0x01;			/* TLV 1: payload, 2-byte length inside */
	l16 = m.len + 2; memcpy(out + n, &l16, 2); n += 2;
	l16 = m.len; memcpy(out + n, &l16, 2); n += 2;
	memcpy(out + n, m.buf, m.len); n += m.len;
	h->type = 0; h->txn = txn++; h->msg = SNS_CLIENT_REQ; h->len = n - sizeof(*h);
	return qrtr_sendto(sock, node, port, out, n);
}

/* Wait for one indication; returns the protocol-buffer event message in *pb. */
static ssize_t next_report(uint8_t *buf, size_t size, const uint8_t **pb, long long deadline)
{
	struct pollfd pfd = { .fd = sock, .events = POLLIN };
	struct sockaddr_qrtr sq;
	socklen_t sl;
	ssize_t len;

	for (;;) {
		long long left = deadline - now_ms();
		const struct hdr *h = (void *)buf;
		size_t off = sizeof(*h);

		if (left <= 0 || poll(&pfd, 1, left) <= 0)
			return 0;
		sl = sizeof(sq);
		len = recvfrom(sock, buf, size, 0, (void *)&sq, &sl);
		if (len < (ssize_t)sizeof(*h) || sq.sq_node != node || sq.sq_port != port)
			continue;
		if (getenv("SSC_DEBUG")) {
			printf("  << type %u msg 0x%04x len %zd:", h->type, h->msg, len);
			for (ssize_t i = sizeof(*h); i < len && i < 60; i++)
				printf(" %02x", buf[i]);
			printf("\n");
		}
		if (h->type == 2) {		/* response: TLV 2 = result, error */
			while (off + 3 <= (size_t)len) {
				uint16_t l; memcpy(&l, buf + off + 1, 2);
				if (buf[off] == 0x02 && l >= 4) {
					uint16_t r[2]; memcpy(r, buf + off + 3, 4);
					if (r[0])
						printf("request refused: QMI error %u\n", r[1]);
				}
				off += 3 + l;
			}
			continue;
		}
		if (h->type != 4 || (h->msg != SNS_CLIENT_REPORT_IND && h->msg != SNS_CLIENT_JUMBO_REPORT_IND))
			continue;
		while (off + 3 <= (size_t)len) {
			uint16_t l; memcpy(&l, buf + off + 1, 2);
			if (buf[off] == 0x02 && l >= 2) {
				uint16_t pl; memcpy(&pl, buf + off + 3, 2);
				*pb = buf + off + 5;
				return pl;
			}
			off += 3 + l;
		}
	}
}

static int lookup(const char *type, struct suid *out, int max)
{
	static const struct suid lookup_sensor = { 0xababababababababull, 0xababababababababull };
	struct pb req = { .len = 0 };
	uint8_t buf[8192];
	const uint8_t *pb;
	long long deadline = now_ms() + 1500;
	ssize_t len;
	int n = 0;

	pb_bytes(&req, 1, type, strlen(type));	/* sns_suid_req.data_type */
	pb_uint(&req, 3, 1);			/* default_only */
	if (send_request(lookup_sensor, MSGID_SUID_REQ, req.buf, req.len) < 0)
		return -1;
	while ((len = next_report(buf, sizeof(buf), &pb, deadline)) > 0) {
		const uint8_t *p = pb, *end = pb + len;
		struct field f, e, s, u;
		while (pb_next(&p, end, &f)) {
			const uint8_t *ep, *eend;
			uint32_t id = 0;
			const uint8_t *payload = NULL; size_t plen = 0;
			if (f.num != 2 || f.wire != 2)
				continue;		/* events */
			ep = f.data; eend = f.data + f.len;
			while (pb_next(&ep, eend, &e)) {
				if (e.num == 1) id = e.val;
				if (e.num == 3) { payload = e.data; plen = e.len; }
			}
			if (id != MSGID_SUID_EVENT || !payload)
				continue;
			{	/* sns_suid_event { data_type = 1, repeated suid = 2 } */
				const uint8_t *sp = payload, *send = payload + plen;
				int mine = 0, count = 0;
				struct suid found[8];
				while (pb_next(&sp, send, &s)) {
					if (s.num == 1 && s.len == strlen(type) && !memcmp(s.data, type, s.len))
						mine = 1;
					if (s.num == 2 && s.wire == 2 && count < 8) {
						const uint8_t *up = s.data, *uend = s.data + s.len;
						found[count].low = found[count].high = 0;
						while (pb_next(&up, uend, &u)) {
							if (u.num == 1) found[count].low = u.val;
							if (u.num == 2) found[count].high = u.val;
						}
						count++;
					}
				}
				if (mine) {
					for (int i = 0; i < count && n < max; i++)
						out[n++] = found[i];
					return n;
				}
			}
		}
	}
	return n;
}

int main(int argc, char **argv)
{
	static const char *types[] = { "accel", "gyro", "mag", "proximity", "ambient_light", "pressure",
		"sar", "gravity", "rotv", "game_rv", "step_detect", "pedometer", "amd", "device_orient",
		"sig_motion", "tilt", "hall", "sensor_temperature", "registry", NULL };
	uint8_t buf[512];
	struct sockaddr_qrtr sq;
	struct qrtr_packet pkt;
	struct pollfd pfd;
	socklen_t sl;
	ssize_t len;
	struct suid ids[8];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (getenv("SSC_UID")) {
		int id = atoi(getenv("SSC_UID"));
		if (setgroups(0, NULL) || setgid(id) || setuid(id)) {
			perror("dropping privileges");
			return 1;
		}
		printf("running as uid %d gid %d\n", (int)getuid(), (int)getgid());
	}
	sock = qrtr_open(0);
	if (sock < 0 || qrtr_new_lookup(sock, SNS_SERVICE, 0, 0) < 0)
		return 1;
	pfd.fd = sock; pfd.events = POLLIN;
	while (poll(&pfd, 1, 2000) > 0) {
		sl = sizeof(sq);
		len = recvfrom(sock, buf, sizeof(buf), 0, (void *)&sq, &sl);
		if (len <= 0 || qrtr_decode(&pkt, buf, len, &sq) < 0 || pkt.type != QRTR_TYPE_NEW_SERVER)
			continue;
		if (!pkt.service && !pkt.node && !pkt.port)
			break;
		if (pkt.service == SNS_SERVICE && !port) { node = pkt.node; port = pkt.port; }
	}
	if (!port) {
		printf("no sensor service on QRTR (is the audio DSP up?)\n");
		return 1;
	}
	printf("sensor service at %u:%u\n", node, port);

	if (argc > 2 && !strcmp(argv[1], "read")) {
		float hz = argc > 3 ? atof(argv[3]) : 5;
		struct pb cfg = { .len = 0 };
		const uint8_t *pb;
		uint8_t big[8192];
		long long end;
		int n = lookup(argv[2], ids, 8), shown = 0, events = 0;
		uint32_t bits;

		printf("%s: %d sensor(s)\n", argv[2], n);
		if (n <= 0)
			return 2;
		memcpy(&bits, &hz, 4);
		pb_fixed32(&cfg, 1, bits);		/* sns_std_sensor_config.sample_rate */
		if (hz > 0)
			send_request(ids[0], MSGID_STD_SENSOR_CONFIG, cfg.buf, cfg.len);
		else
			send_request(ids[0], MSGID_ON_CHANGE_CONFIG, NULL, 0);
		end = now_ms() + 3000;
		while ((len = next_report(big, sizeof(big), &pb, end)) > 0) {
			const uint8_t *p = pb, *e = pb + len;
			struct field f, ev, d;
			while (pb_next(&p, e, &f)) {
				const uint8_t *ep, *eend, *payload = NULL;
				size_t plen = 0;
				uint32_t id = 0;
				uint64_t ticks = 0;
				if (f.num != 2 || f.wire != 2)
					continue;
				ep = f.data; eend = f.data + f.len;
				while (pb_next(&ep, eend, &ev)) {
					if (ev.num == 1) id = ev.val;
					if (ev.num == 2) ticks = ev.val;
					if (ev.num == 3) { payload = ev.data; plen = ev.len; }
				}
				events++;
				if (shown >= 6)
					continue;
				if (getenv("SSC_TIME")) {
					/* is the hub's time stamp the ARM generic timer's count? */
					uint64_t count, freq;
					__asm__ volatile("mrs %0, cntvct_el0" : "=r"(count));
					__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
					printf("  [stamp %llu, counter now %llu at %llu Hz: %.2f ms old]",
					       (unsigned long long)ticks, (unsigned long long)count, (unsigned long long)freq,
					       (double)(int64_t)(count - ticks) * 1000.0 / (double)freq);
				}
				printf("  event id %u, %zu bytes", id, plen);
				if (id == MSGID_STD_SENSOR_EVENT && payload) {
					const uint8_t *dp = payload, *dend = payload + plen;
					while (pb_next(&dp, dend, &d)) {
						if (d.num == 1 && d.wire == 2) {	/* packed floats */
							double sq = 0;
							printf(":");
							for (size_t i = 0; i + 4 <= d.len; i += 4) {
								float v; memcpy(&v, d.data + i, 4);
								printf(" %.3f", v); sq += (double)v * v;
							}
							printf("  |v| = %.3f", sqrt(sq));
						}
					}
				}
				if (id != MSGID_STD_SENSOR_EVENT && payload) {
					printf(":");
					for (size_t i = 0; i < plen && i < 40; i++)
						printf(" %02x", payload[i]);
				}
				printf("\n");
				shown++;
			}
		}
		printf("%d events in 3 s\n", events);
		return 0;
	}

	{
		const char **list = types;
		if (argc > 2 && !strcmp(argv[1], "types"))
			list = (const char **)argv + 2;
		for (int i = 0; list[i]; i++) {
			int n = lookup(list[i], ids, 8);
			printf("%-20s %s\n", list[i], n < 0 ? "send failed" : n == 0 ? "none" : n == 1 ? "1 sensor" : "several");
		}
	}
	return 0;
}
