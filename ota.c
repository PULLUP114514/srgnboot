// SPDX-License-Identifier: GPL-2.0+
// SPI batch protocol derived from the ePass sunxi bmc_ota implementation.
#include <errno.h>
#include <string.h>
#include <zlib.h>
#include "flash.h"
#include "maintenance.h"
#include "sha256.h"

#define SPI(r) (0x04025000UL + (r))
#define OTA_IDLE_TIMEOUT_MS 120000
#define OTA_MAGIC 0x31555042
struct ota_frame {
	u32 magic, op, session, seq, offset, length, arg, status;
	u8 data[2016];
	u32 crc;
};
static struct ota_frame tx, rx;
static u32 total, consumed, durable, target, session, seq;
static u8 expected[32];
static sha256_ctx hash;

static ulong get_timer(ulong start)
{
    return counter_ticks() / 24000 - start;
}

static int ota_xfer(void)
{
    tx.magic = OTA_MAGIC;
    tx.crc = crc32(0, (const u8 *)&tx, sizeof(tx) - 4);
    writel(BIT(12) | 1, SPI(0x24));
    udelay(200);
    if (spi_bytes((const u8 *)&tx, (u8 *)&rx, sizeof(rx)))
        return -ETIMEDOUT;
    if (rx.magic != OTA_MAGIC || rx.length > sizeof(rx.data) ||
        rx.crc != crc32(0, (const u8 *)&rx, sizeof(rx) - 4))
        return -EBADMSG;
    return 0;
}

int falcon_ota_boot(void)
{
    if (falcon_spi_init())
        return -EIO;
    tx.op = 1;
    tx.arg = 1;
    ulong start = get_timer(0);
    do {
        if (!ota_xfer() && !rx.op && !rx.length && !rx.session && !rx.seq &&
            !rx.status && !rx.offset && rx.arg <= 1)
            return rx.arg ? maintenance_run(false) : 0;
    } while (get_timer(start) < 500);
    return -ETIMEDOUT;
}

static int accept_begin(void)
{
    if (rx.seq != 1 || rx.offset || rx.length != 40 || !rx.session)
        return -EINVAL;
    memcpy(&total, rx.data, 4);
    memcpy(&target, rx.data + 4, 4);
    memcpy(expected, rx.data + 8, 32);
    session = rx.session;
    consumed = durable = seq = 0;
    sha256_init(&hash);
    return flash_begin(target, total);
}

static int write_data(const u8 *data, unsigned length)
{
    int rc = flash_data(data, length);
    if (rc)
        return rc;
    sha256_update(&hash, data, length);
    consumed += length;
    durable = flash_durable();
    return 0;
}

static int accept_end(void)
{
    u8 digest[32];
    if (rx.length || rx.offset != total || consumed != total)
        return -EINVAL;
    sha256_final(&hash, digest);
    if (memcmp(digest, expected, 32))
        return -EBADMSG;
    int rc = flash_end();
    durable = flash_durable();
    return rc;
}

#define OTA_FAST_CAP   0x3241544f
#define OTA_FAST_POLL  0x5041544f
#define OTA_FAST_FETCH 0x4641544f
#define OTA_FAST_ACK   0x4141544f
#define OTA_FAST_NACK  0x4e41544f
#define OTA_FAST_DATA  14
#define OTA_FAST_HDR   24
#define OTA_FAST_BATCH 16
static struct {
	u32 first, last, first_crc;
} fast_ack;

static int fast_command(u32 op, u32 sequence, u32 offset, u32 value, unsigned int bytes)
{
	static u32 request[sizeof(rx) / sizeof(u32)];

	request[0] = op;
	request[1] = session;
	request[2] = sequence;
	request[3] = offset;
	request[4] = value;
	request[5] = crc32(0, (const u8 *)request, 20);
	writel(0, SPI(0x24)); /* OSC24M with CDR1 /1. */
	udelay(80);
	return spi_bytes((const u8 *)request, (u8 *)&rx, bytes);
}

static bool fast_valid(void)
{
	return rx.magic == OTA_MAGIC && rx.length <= sizeof(rx.data) &&
	       rx.crc == crc32(0, (const u8 *)&rx, sizeof(rx) - 4);
}

static int fast_poll(void)
{
	int ret = fast_command(OTA_FAST_POLL, 0, 0, 0, OTA_FAST_HDR);

	if (ret)
		return ret;
	/* The unprotected prefix is only a readiness hint. Read and verify the
	 * complete frame before dispatching a DATA, END or ABORT. */
	if (rx.magic != OTA_MAGIC || !rx.op)
		return -EAGAIN;
	ret = fast_command(OTA_FAST_POLL, 0, 0, 0, sizeof(rx));
	return ret ? ret : fast_valid() ? 0 : -EBADMSG;
}

static int accept_fast_batch(void)
{
	u8 *buffer = (void *)0x40a00000UL;
	u32 first = rx.arg, last = rx.status, signature = rx.crc;
	u32 used = 0, n, offset;
	int ret;

	if (!session || rx.session != session || !first || rx.seq != first ||
	    last < first || last - first >= OTA_FAST_BATCH)
		return -EPROTO;
	if (first == fast_ack.first && last == fast_ack.last &&
	    signature == fast_ack.first_crc && seq == last)
		goto ack;
	if (first != seq + 1 || rx.offset != consumed)
		return -EINVAL;

	/* A failed fragment can be fetched again before any NAND write or hash
	 * update. The receiver commits this batch exactly once. */
	for (n = first; ; ++n) {
		if (rx.op != OTA_FAST_DATA || rx.session != session || rx.seq != n ||
		    rx.arg != first || rx.status != last || rx.offset != consumed + used ||
		    !rx.length || rx.length > total - consumed - used)
			return -EPROTO;
		memcpy(buffer + used, rx.data, rx.length);
		used += rx.length;
		if (n == last)
			break;
		offset = consumed + used;
		/* The first frame is fetched by a POLL, subsequent reads request
		 * the following full fragment on MOSI while receiving this one. */
		if (n == first || rx.length != sizeof(rx.data)) {
			ret = fast_command(OTA_FAST_FETCH, n + 1, offset, 0, OTA_FAST_HDR);
			if (ret) return ret;
		}
		for (unsigned attempt = 0; ; ++attempt) {
			ret = fast_command(OTA_FAST_FETCH, n + 2, offset + sizeof(rx.data),
					   0, sizeof(rx));
			if (!ret && fast_valid() && rx.seq == n + 1 && rx.session == session)
				break;
			if (attempt == 3) return -EBADMSG;
			ret = fast_command(OTA_FAST_FETCH, n + 1, offset, 0, OTA_FAST_HDR);
			if (ret) return ret;
		}
	}
	ret = write_data(buffer, used);
	if (ret) return ret;
	seq = last;
	fast_ack.first = first;
	fast_ack.last = last;
	fast_ack.first_crc = signature;
ack:
	return fast_command(OTA_FAST_ACK, seq, consumed, durable, OTA_FAST_HDR);
}

/* A repeated response is ACKed again; it never advances the NAND cursor. */
int ota_run(void)
{
	unsigned long progress;
	bool active = false, completed = false;
	u32 last_crc = 0;
	int ret;
	bool fast_mode = false;
	memset(&fast_ack, 0, sizeof(fast_ack));
	session = seq = consumed = durable = 0;
	ret = falcon_spi_init(); if (ret) return ret;
	memset(&tx, 0, sizeof(tx)); tx.op = 1;
	tx.arg = 2;
	progress = get_timer(0);
	for (;;) {
		if (get_timer(progress) >= OTA_IDLE_TIMEOUT_MS) {
			ret = -ETIMEDOUT;
			break;
		}
		if (tx.op == 1 && !session)
			tx.offset = tx.offset ? 0 : OTA_FAST_CAP;
		if (fast_mode)
			ret = fast_poll();
		else
			ret = ota_xfer();
		if (ret)
			continue;
		if (rx.op == 13) { ret = -ECANCELED; break; }
		if (rx.op == OTA_FAST_DATA) {
			u32 final_seq = rx.status, old_seq = seq;
			ret = active && !completed ? accept_fast_batch() : -EINVAL;
			if (ret) {
				fast_command(OTA_FAST_NACK, final_seq, consumed, -ret, OTA_FAST_HDR);
				break;
			}
			fast_mode = true;
			if (seq != old_seq)
				progress = get_timer(0);
			continue;
		}
		if (rx.op)
			fast_mode = false;
		if (rx.op == 0) {
			if (rx.arg > 1 || rx.length || rx.session || rx.seq ||
			    rx.offset || rx.status) { ret = -EINVAL; break; }
			if (rx.arg == 1 && !active) {
				active = true;
				progress = get_timer(0);
			}
			if (tx.op != 3) tx.op = 1;
			continue;
		}
		if (active && session && rx.session == session && rx.seq == seq) {
			if (rx.crc != last_crc) { ret = -EINVAL; break; }
			continue;
		}
		if (rx.op == 10 && (!session || (completed && rx.session != session))) {
			memset(&fast_ack, 0, sizeof(fast_ack));
			active = true; completed = false;  ret = accept_begin();
		} else if (completed || rx.session != session || rx.seq != seq + 1 || !session) {
			ret = -EINVAL;
		} else if (rx.op == 11 && rx.offset == consumed)
			ret = write_data(rx.data, rx.length);
		else if (rx.op == 12) ret = accept_end();
		else ret = -EINVAL;
		if (ret) break;
		progress = get_timer(0); seq = rx.seq; last_crc = rx.crc;
		memset(&tx, 0, sizeof(tx)); tx.op = 3; tx.session = session;
		tx.seq = seq; tx.offset = consumed; tx.arg = durable;
		if (rx.op == 12) {
			completed = true;
			ret = ota_xfer();
			if (ret == -EBADMSG) ret = 0;
			if (ret) break;
			/* END is still replayable while the host prepares the next image. */
		}
	}
	if (ret) {
		memset(&tx, 0, sizeof(tx)); tx.op = 4; tx.session = session;
		tx.seq = seq; tx.offset = consumed; tx.arg = durable; tx.status = -ret;
		if (rx.session && rx.op >= 10 && rx.op <= 13) {
			tx.session = rx.session;
			tx.seq = rx.seq;
		}
		ota_xfer();
	}
	return ret;
}
