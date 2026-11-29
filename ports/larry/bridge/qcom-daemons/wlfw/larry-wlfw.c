// SPDX-License-Identifier: BSD-3-Clause
/*
 * larry-wlfw: the user-space half of starting the Wi-Fi firmware on the OnePlus Nord N30
 * (SM6375 + WCN3988).
 *
 * The WLAN firmware (wlanmdsp.mbn) runs inside the modem and offers the QMI service
 * "WLFW".  The kernel (icnss2) does the memory and power part of the handshake; the board
 * data file, the regulatory database, the MAC address and the calibration report come
 * from user space -- on Android from the closed cnss-daemon.  Without them the firmware
 * waits for ever and no wlan driver can attach (icnss2 logs "QMI Server Connected" and
 * then nothing).  This is that part and no more; what is sent, and in which order, is
 * what cnss-daemon on this phone sends:
 *
 *   indication register (client id "DMON") -> wait for "MSA ready" -> capabilities
 *   -> regdb.bin -> bdwlan*.bin -> calibration report -> MAC address (from the modem)
 *
 * Not done: caching the calibration results between boots (cnss-daemon keeps them in
 * /data/vendor/wifi/wlfw_cal_NN.bin); the firmware calibrates on every start instead.
 *
 * usage: larry-wlfw [-n] [-b FILE] [-r FILE]
 *   -b FILE   board data file to send instead of the one chosen for this handset
 *   -r FILE   regulatory database instead of the stock one ("" = send none)
 *   -n        ask and log only: nothing is downloaded to the firmware
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <linux/soc/qcom/qmi.h>		/* compat/: kernel type names for libqrtr */
#include "qmi_wlfw_v01.h"

/* the phone's own Android partitions, mounted read-only by larry-mounts.sh */
#define ODM_WIFI	"/vendor/android/odm/etc/wifi/"
#define MODEM_IMAGE	"/vendor/android/vendor/firmware_mnt/image/"

#define WLFW_CLIENT_ID		0x444d4f4e	/* cnss-daemon's; the kernel is 0x4b4e454c */
#define BDF_TYPE_BIN		0
#define BDF_TYPE_REGDB		4
#define BOARD_ID_NONE		0xff

#define DMS_SERVICE_ID			2
#define QMI_DMS_GET_MAC_ADDRESS		0x5c
#define DMS_DEVICE_MAC_WLAN		0

struct dms_get_mac_req {
	uint32_t device;
};

struct dms_get_mac_resp {
	struct qmi_response_type_v01 resp;
	uint8_t mac_valid;
	uint32_t mac_len;
	uint8_t mac[8];
};

static struct qmi_elem_info dms_get_mac_req_ei[] = {
	{ QMI_SIGNED_4_BYTE_ENUM, 1, sizeof(uint32_t), NO_ARRAY, 0x01,
	  offsetof(struct dms_get_mac_req, device) },
	{}
};

static struct qmi_elem_info dms_get_mac_resp_ei[] = {
	{ QMI_STRUCT, 1, sizeof(struct qmi_response_type_v01), NO_ARRAY, 0x02,
	  offsetof(struct dms_get_mac_resp, resp), qmi_response_type_v01_ei },
	{ QMI_OPT_FLAG, 1, sizeof(uint8_t), NO_ARRAY, 0x10,
	  offsetof(struct dms_get_mac_resp, mac_valid) },
	{ QMI_DATA_LEN, 1, sizeof(uint8_t), NO_ARRAY, 0x10,
	  offsetof(struct dms_get_mac_resp, mac_len) },
	{ QMI_UNSIGNED_1_BYTE, 8, sizeof(uint8_t), VAR_LEN_ARRAY, 0x10,
	  offsetof(struct dms_get_mac_resp, mac) },
	{}
};

struct qmi_hdr {
	uint8_t type;
	uint16_t txn;
	uint16_t msg;
	uint16_t len;
} __attribute__((packed));

struct peer {
	const char *name;
	uint32_t service;
	uint32_t node, port;
	bool up;
};

static struct peer wlfw = { "WLFW", WLFW_SERVICE_ID_V01 };
static struct peer dms = { "DMS", DMS_SERVICE_ID };
static int sock;
static unsigned int next_txn = 1;
static bool msa_ready, fw_ready;
static bool dry_run;
static const char *bdf_override, *regdb_override;

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void indication(unsigned int msg)
{
	switch (msg) {
	case QMI_WLFW_MSA_READY_IND_V01:
		msa_ready = true;
		printf("[WLFW] indication: MSA ready\n");
		break;
	case QMI_WLFW_FW_READY_IND_V01:
		fw_ready = true;
		printf("[WLFW] indication: firmware ready\n");
		break;
	default:
		printf("[WLFW] indication 0x%02x\n", msg);
	}
}

/*
 * Take one packet off the socket (waiting until @deadline, or for ever if it is negative).
 * Servers coming and going and firmware indications are handled here.  Returns the length
 * of a data packet from @from stored in @buf, 0 for anything else, -1 at the deadline.
 */
static ssize_t pump(long long deadline, const struct peer *from, void *buf, size_t size)
{
	struct sockaddr_qrtr sq;
	struct qrtr_packet pkt;
	struct pollfd pfd = { .fd = sock, .events = POLLIN };
	struct peer *peers[] = { &wlfw, &dms };
	const struct qmi_hdr *hdr = buf;
	socklen_t sl = sizeof(sq);
	long long left = -1;
	ssize_t len;
	size_t i;

	if (deadline >= 0) {
		left = deadline - now_ms();
		if (left <= 0)
			return -1;
	}
	if (poll(&pfd, 1, left) <= 0)
		return left < 0 ? 0 : -1;

	len = recvfrom(sock, buf, size, 0, (void *)&sq, &sl);
	if (len < 0) {
		if (errno == ENETRESET)		/* the name service says a node restarted */
			return 0;
		printf("[WLFW] recvfrom: %s\n", strerror(errno));
		sleep(1);
		return 0;
	}
	if (qrtr_decode(&pkt, buf, len, &sq) < 0)
		return 0;

	switch (pkt.type) {
	case QRTR_TYPE_NEW_SERVER:
	case QRTR_TYPE_DEL_SERVER:
		for (i = 0; i < 2; i++) {
			struct peer *p = peers[i];

			if (pkt.service != p->service || (!pkt.node && !pkt.port))
				continue;
			if (pkt.type == QRTR_TYPE_NEW_SERVER) {
				p->node = pkt.node;
				p->port = pkt.port;
				p->up = true;
				printf("[WLFW] %s service at %u:%u\n", p->name, p->node, p->port);
			} else if (p->up && p->node == pkt.node && p->port == pkt.port) {
				p->up = false;
				printf("[WLFW] %s service gone\n", p->name);
			}
		}
		return 0;
	case QRTR_TYPE_DATA:
		if ((size_t)len < sizeof(*hdr))
			return 0;
		if (pkt.node == wlfw.node && pkt.port == wlfw.port && hdr->type == QMI_INDICATION) {
			indication(hdr->msg);
			return 0;
		}
		if (from && pkt.node == from->node && pkt.port == from->port)
			return len;
		return 0;
	default:
		return 0;
	}
}

/* One request and its response.  Returns 0, or -1 with the reason logged. */
static int transact(struct peer *to, const char *what, unsigned int msg,
		    const void *req, struct qmi_elem_info *req_ei,
		    void *resp, struct qmi_elem_info *resp_ei, const struct qmi_response_type_v01 *result)
{
	static char out[8192], in[8192];
	struct qrtr_packet pkt = { .data = out, .data_len = sizeof(out) };
	struct qrtr_packet rpkt = { 0 };
	unsigned int txn = next_txn++ & 0xffff;
	long long deadline = now_ms() + 10000;
	const struct qmi_hdr *hdr = (void *)in;
	ssize_t len;
	int ret;

	if (!txn)
		txn = next_txn++ & 0xffff;
	len = qmi_encode_message(&pkt, QMI_REQUEST, msg, txn, req, req_ei);
	if (len < 0) {
		printf("[WLFW] %s: cannot encode the request (%zd)\n", what, len);
		return -1;
	}
	if (qrtr_sendto(sock, to->node, to->port, pkt.data, pkt.data_len) < 0) {
		printf("[WLFW] %s: send failed: %s\n", what, strerror(errno));
		return -1;
	}
	for (;;) {
		len = pump(deadline, to, in, sizeof(in));
		if (len < 0) {
			printf("[WLFW] %s: no response in 10 s\n", what);
			return -1;
		}
		if (!to->up) {
			printf("[WLFW] %s: the %s service went away\n", what, to->name);
			return -1;
		}
		if (len == 0 || hdr->type != QMI_RESPONSE || hdr->msg != msg || hdr->txn != txn)
			continue;
		rpkt.type = QRTR_TYPE_DATA;
		rpkt.data = in;
		rpkt.data_len = len;
		ret = qmi_decode_message(resp, NULL, &rpkt, QMI_RESPONSE, msg, resp_ei);
		if (ret < 0) {
			printf("[WLFW] %s: cannot decode the response (%d)\n", what, ret);
			return -1;
		}
		if (result->result != QMI_RESULT_SUCCESS_V01) {
			printf("[WLFW] %s: refused, result %u error %u\n", what,
			       result->result, result->error);
			return -1;
		}
		return 0;
	}
}

static char *read_file(const char *path, size_t *size)
{
	struct stat sb;
	char *data;
	int fd;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &sb) < 0 || sb.st_size <= 0 || sb.st_size > (1 << 20)) {
		close(fd);
		return NULL;
	}
	data = malloc(sb.st_size);
	if (!data || read(fd, data, sb.st_size) != sb.st_size) {
		free(data);
		close(fd);
		return NULL;
	}
	close(fd);
	*size = sb.st_size;
	return data;
}

static int read_number(const char *path)
{
	char text[32] = "";
	int fd = open(path, O_RDONLY);

	if (fd < 0)
		return -1;
	if (read(fd, text, sizeof(text) - 1) <= 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return atoi(text);
}

/* Send one file to the firmware in 6144-byte segments. */
static int download(const char *path, int bdf_type)
{
	static struct wlfw_bdf_download_req_msg_v01 req;
	struct wlfw_bdf_download_resp_msg_v01 resp;
	size_t size, off = 0;
	char what[160];
	char *data;
	int ret = 0;

	data = read_file(path, &size);
	if (!data)
		return -ENOENT;
	if (dry_run) {
		printf("[WLFW] would send %s (%zu bytes, type %d)\n", path, size, bdf_type);
		free(data);
		return 0;
	}

	memset(&req, 0, sizeof(req));
	req.valid = 1;
	req.file_id_valid = 1;
	req.file_id = 0;
	req.total_size_valid = 1;
	req.total_size = size;
	req.seg_id_valid = 1;
	req.data_valid = 1;
	req.end_valid = 1;
	req.bdf_type_valid = 1;
	req.bdf_type = bdf_type;
	while (off < size) {
		req.data_len = size - off > QMI_WLFW_MAX_DATA_SIZE_V01 ?
			       QMI_WLFW_MAX_DATA_SIZE_V01 : size - off;
		memcpy(req.data, data + off, req.data_len);
		req.end = off + req.data_len == size;

		snprintf(what, sizeof(what), "%s segment %u", path, req.seg_id);
		memset(&resp, 0, sizeof(resp));
		if (transact(&wlfw, what, QMI_WLFW_BDF_DOWNLOAD_REQ_V01,
			     &req, wlfw_bdf_download_req_msg_v01_ei,
			     &resp, wlfw_bdf_download_resp_msg_v01_ei, &resp.resp) < 0) {
			ret = -EIO;
			break;
		}
		off += req.data_len;
		req.seg_id++;
	}
	free(data);
	if (!ret)
		printf("[WLFW] sent %s (%zu bytes in %u segments, type %d)\n", path, size,
		       req.seg_id, bdf_type);
	return ret;
}

static int download_first(const char *name, int bdf_type)
{
	const char *dirs[] = { ODM_WIFI, MODEM_IMAGE };
	char path[160];
	size_t i;
	int ret;

	for (i = 0; i < 2; i++) {
		snprintf(path, sizeof(path), "%s%s", dirs[i], name);
		ret = download(path, bdf_type);
		if (ret != -ENOENT)
			return ret;
	}
	return -ENOENT;
}

/*
 * The board data file, by cnss-daemon's rules for this phone:
 *   - a board id programmed into the chip names it: bdwlan.bNN, or bdwlan.NNN from 0x100
 *   - without one (0xff) it follows the hardware variant.  Project 22872 (/proc/oplusVersion
 *     /prjName): RF type 1, 6 or 7 -> bdwlan_in.bin; 3 or 4 -> bdwlan_us.bin; all other
 *     projects and types -> bdwlan.bin
 *   - chip id 0x4320 (other foundry) first tries the name with a 'u' before the dot
 * Each name is looked for in /odm/etc/wifi, then in the modem image.
 */
static int download_board_data(uint32_t chip_id, uint32_t board_id)
{
	char name[32], other[40];
	char *dot;
	int rf, ret;

	if (bdf_override)
		return download(bdf_override, BDF_TYPE_BIN);

	if (board_id != BOARD_ID_NONE) {
		snprintf(name, sizeof(name), board_id >= 0x100 ? "bdwlan.%03x" : "bdwlan.b%02x", board_id);
	} else {
		strcpy(name, "bdwlan.bin");
		if (read_number("/proc/oplusVersion/prjName") == 22872) {
			rf = read_number("/proc/oplusVersion/RFType");
			if (rf == 1 || rf == 6 || rf == 7)
				strcpy(name, "bdwlan_in.bin");
			else if (rf == 3 || rf == 4)
				strcpy(name, "bdwlan_us.bin");
			printf("[WLFW] project 22872, RF type %d\n", rf);
		}
	}
	if (chip_id == 0x4320) {
		dot = strchr(name, '.');
		snprintf(other, sizeof(other), "%.*su%s", (int)(dot - name), name, dot);
		ret = download_first(other, BDF_TYPE_BIN);
		if (ret != -ENOENT)
			return ret;
	}
	ret = download_first(name, BDF_TYPE_BIN);
	if (ret == -ENOENT)
		printf("[WLFW] no board data file %s\n", name);
	return ret;
}

/*
 * The phone's Wi-Fi address is kept by the modem (NV); the firmware gets it from here.
 * The modem returns it last byte first.  As in cnss-daemon, an address that is all zero
 * or whose first byte has the group or the locally-administered bit set is not used; then
 * none is sent (cnss-daemon makes one up from the serial number) and the wlan driver
 * falls back to its own default.
 */
static void send_mac_address(void)
{
	struct dms_get_mac_req mreq = { DMS_DEVICE_MAC_WLAN };
	struct dms_get_mac_resp mresp;
	struct wlfw_mac_addr_req_msg_v01 req = { 0 };
	struct wlfw_mac_addr_resp_msg_v01 resp = { 0 };
	static const uint8_t zero[6];
	long long deadline = now_ms() + 15000;
	static char buf[8192];
	int i;

	while (!dms.up && wlfw.up && pump(deadline, NULL, buf, sizeof(buf)) >= 0)
		;
	if (!wlfw.up)
		return;
	if (!dms.up) {
		printf("[WLFW] no DMS service in the modem: MAC address not set\n");
		return;
	}
	memset(&mresp, 0, sizeof(mresp));
	if (transact(&dms, "get MAC address", QMI_DMS_GET_MAC_ADDRESS, &mreq, dms_get_mac_req_ei,
		     &mresp, dms_get_mac_resp_ei, &mresp.resp) < 0)
		return;
	if (!mresp.mac_valid || mresp.mac_len != 6 || !memcmp(mresp.mac, zero, 6) ||
	    (mresp.mac[5] & 3)) {
		printf("[WLFW] the modem has no usable Wi-Fi MAC address (%s): not set\n",
		       !mresp.mac_valid ? "none returned" : mresp.mac_len != 6 ? "wrong length" :
		       !memcmp(mresp.mac, zero, 6) ? "all zero" : "group or local bit set");
		return;
	}
	req.mac_addr_valid = 1;
	for (i = 0; i < 6; i++)
		req.mac_addr[i] = mresp.mac[5 - i];
	if (dry_run) {
		printf("[WLFW] would set MAC address %02x:%02x:%02x:..\n",
		       req.mac_addr[0], req.mac_addr[1], req.mac_addr[2]);
		return;
	}
	if (transact(&wlfw, "set MAC address", QMI_WLFW_MAC_ADDR_REQ_V01,
		     &req, wlfw_mac_addr_req_msg_v01_ei,
		     &resp, wlfw_mac_addr_resp_msg_v01_ei, &resp.resp) == 0)
		printf("[WLFW] MAC address %02x:%02x:%02x:.. given to the firmware\n",
		       req.mac_addr[0], req.mac_addr[1], req.mac_addr[2]);
}

/* Everything the firmware needs from user space, once per start of the WLFW service. */
static void serve(void)
{
	struct wlfw_ind_register_req_msg_v01 ireq = { 0 };
	struct wlfw_ind_register_resp_msg_v01 iresp = { 0 };
	struct wlfw_cap_req_msg_v01 creq = { 0 };
	static struct wlfw_cap_resp_msg_v01 cresp;
	struct wlfw_cal_report_req_msg_v01 rreq = { 0 };
	struct wlfw_cal_report_resp_msg_v01 rresp = { 0 };
	uint32_t chip_id = 0, board_id = BOARD_ID_NONE;
	long long deadline;
	static char buf[8192];
	const char *regdb;
	int ret;

	msa_ready = fw_ready = false;

	ireq.fw_ready_enable_valid = 1;
	ireq.fw_ready_enable = 1;
	ireq.msa_ready_enable_valid = 1;
	ireq.msa_ready_enable = 1;
	ireq.client_id_valid = 1;
	ireq.client_id = WLFW_CLIENT_ID;
	if (transact(&wlfw, "indication register", QMI_WLFW_IND_REGISTER_REQ_V01,
		     &ireq, wlfw_ind_register_req_msg_v01_ei,
		     &iresp, wlfw_ind_register_resp_msg_v01_ei, &iresp.resp) < 0)
		return;
	printf("[WLFW] registered, firmware status 0x%llx\n",
	       iresp.fw_status_valid ? (unsigned long long)iresp.fw_status : 0ULL);
	if (iresp.fw_status_valid) {
		msa_ready |= !!(iresp.fw_status & QMI_WLFW_MSA_READY_V01);
		fw_ready |= !!(iresp.fw_status & QMI_WLFW_FW_READY_V01);
	}

	/* the kernel hands the firmware its memory first */
	deadline = now_ms() + 20000;
	while (!msa_ready && !fw_ready && wlfw.up && pump(deadline, NULL, buf, sizeof(buf)) >= 0)
		;
	if (!wlfw.up)
		return;
	if (!msa_ready && !fw_ready)
		printf("[WLFW] no \"MSA ready\" in 20 s, going on\n");

	memset(&cresp, 0, sizeof(cresp));
	if (transact(&wlfw, "capabilities", QMI_WLFW_CAP_REQ_V01, &creq, wlfw_cap_req_msg_v01_ei,
		     &cresp, wlfw_cap_resp_msg_v01_ei, &cresp.resp) == 0) {
		if (cresp.chip_info_valid)
			chip_id = cresp.chip_info.chip_id;
		if (cresp.board_info_valid)
			board_id = cresp.board_info.board_id;
		printf("[WLFW] chip id 0x%x family 0x%x, board id 0x%x, soc id 0x%x, firmware 0x%x %s, build %s\n",
		       chip_id, cresp.chip_info_valid ? cresp.chip_info.chip_family : 0, board_id,
		       cresp.soc_info_valid ? cresp.soc_info.soc_id : 0,
		       cresp.fw_version_info_valid ? cresp.fw_version_info.fw_version : 0,
		       cresp.fw_version_info_valid ? cresp.fw_version_info.fw_build_timestamp : "",
		       cresp.fw_build_id_valid ? cresp.fw_build_id : "");
	}
	if (fw_ready) {
		printf("[WLFW] the firmware is ready already: nothing to send\n");
		return;
	}

	regdb = regdb_override ? regdb_override : ODM_WIFI "regdb.bin";
	if (*regdb) {
		ret = download(regdb, BDF_TYPE_REGDB);
		if (ret == -ENOENT)
			printf("[WLFW] no regulatory database %s\n", regdb);
		if (!wlfw.up)
			return;
	}
	if (download_board_data(chip_id, board_id) < 0)
		return;
	if (dry_run) {
		send_mac_address();
		return;
	}

	/* no calibration data kept from an earlier start: the firmware calibrates now */
	if (transact(&wlfw, "calibration report", QMI_WLFW_CAL_REPORT_REQ_V01,
		     &rreq, wlfw_cal_report_req_msg_v01_ei,
		     &rresp, wlfw_cal_report_resp_msg_v01_ei, &rresp.resp) < 0)
		return;
	printf("[WLFW] calibration report sent\n");

	send_mac_address();
}

int main(int argc, char **argv)
{
	static char buf[8192];
	bool served = false;
	uint32_t port = 0;
	int opt;

	while ((opt = getopt(argc, argv, "b:nr:")) != -1) {
		switch (opt) {
		case 'b':
			bdf_override = optarg;
			break;
		case 'n':
			dry_run = true;
			break;
		case 'r':
			regdb_override = optarg;
			break;
		default:
			fprintf(stderr, "usage: %s [-n] [-b FILE] [-r FILE]\n", argv[0]);
			return 1;
		}
	}

	sock = qrtr_open(0);
	if (sock < 0) {
		fprintf(stderr, "[WLFW] cannot open a QRTR socket\n");
		return 1;
	}
	if (qrtr_new_lookup(sock, WLFW_SERVICE_ID_V01, WLFW_SERVICE_VERS_V01, 0) < 0 ||
	    qrtr_new_lookup(sock, DMS_SERVICE_ID, 1, 0) < 0) {
		fprintf(stderr, "[WLFW] cannot register the service lookups\n");
		return 1;
	}
	printf("[WLFW] waiting for the Wi-Fi firmware\n");

	for (;;) {
		if (!wlfw.up) {
			served = false;
		} else if (!served || port != wlfw.port) {
			served = true;
			port = wlfw.port;
			serve();
			continue;
		}
		pump(-1, NULL, buf, sizeof(buf));
	}
}
