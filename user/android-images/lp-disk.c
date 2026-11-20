/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "lp.h"
#include "io.h"
#include <mbedtls/sha256.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int checksum(void *data, size_t size, uint8_t *field)
{
	uint8_t saved[32], hash[32];

	memcpy(saved, field, 32);
	memset(field, 0, 32);
	int rc = mbedtls_sha256(data, size, hash, 0);
	memcpy(field, saved, 32);
	return rc || memcmp(saved, hash, 32) ? EBADMSG : 0;
}

static int geometry(int fd, struct lp_model *m)
{
	struct lp_geometry valid = {0};

	for (int i = 1; i <= 2; i++) {
		struct lp_geometry g;
		int rc = image_io(fd, i * 4096, &g, sizeof(g), 0);

		if (rc || g.magic != 0x616c4467 || g.size != sizeof(g) ||
		    checksum(&g, sizeof(g), g.hash))
			continue;
		if (!g.slots || g.slots > 16 || !g.capacity || g.capacity > LP_LIMIT ||
		    g.capacity % 512 || g.block < 512 || g.block > 65536 ||
		    (g.block & (g.block - 1)) ||
		    LP_BASE + 2ULL * g.slots * g.capacity > m->medium)
			return EINVAL;
		if (valid.magic && memcmp(&valid, &g, sizeof(g)))
			return EBADMSG;
		valid = g;
	}
	m->g = valid;
	return valid.magic ? 0 : EBADMSG;
}

static void release(struct lp_model *m)
{
	free(m->parts);
	free(m->ext);
	free(m->groups);
	m->parts = NULL;
	m->ext = NULL;
	m->groups = NULL;
}

static int decode(struct lp_model *m, uint8_t *buf)
{
	struct lp_header *h = (void *)buf;
	const unsigned int widths[] = {sizeof(*m->parts), sizeof(*m->ext),
				       sizeof(*m->groups), sizeof(m->dev)};
	uint8_t hash[32], *rows[4];
	unsigned int bytes[4];

	if (h->magic != 0x414c5030 || h->major != 10 || h->minor > 2 ||
	    h->size != (h->minor == 2 ? 256 : sizeof(*h)) ||
	    h->bytes > m->g.capacity - h->size || checksum(buf, h->size, h->hash))
		return EBADMSG;
	if (mbedtls_sha256(buf + h->size, h->bytes, hash, 0) ||
	    memcmp(hash, h->table_hash, 32))
		return EBADMSG;
	if (h->table[3].count != 1)
		return ENOTSUP;
	for (unsigned int i = 0; i < 4; i++) {
		struct lp_table t = h->table[i];

		if (t.stride != widths[i] || t.offset > h->bytes ||
		    t.count > (h->bytes - t.offset) / t.stride)
			return EINVAL;
		rows[i] = buf + h->size + t.offset;
		bytes[i] = t.count * t.stride;
		for (unsigned int j = 0; j < i; j++)
			if (bytes[i] && bytes[j] && rows[i] < rows[j] + bytes[j] &&
			    rows[j] < rows[i] + bytes[i])
				return EINVAL;
	}
	memcpy(m->header, buf, h->size);
	m->np = h->table[0].count;
	m->ne = h->table[1].count;
	m->ng = h->table[2].count;
	m->parts = malloc(bytes[0] + sizeof(*m->parts));
	m->ext = malloc(bytes[1] + sizeof(*m->ext));
	m->groups = malloc(bytes[2] + sizeof(*m->groups));
	if (!m->parts || !m->ext || !m->groups)
		return ENOMEM;
	memcpy(m->parts, rows[0], bytes[0]);
	memcpy(m->ext, rows[1], bytes[1]);
	memcpy(m->groups, rows[2], bytes[2]);
	memcpy(&m->dev, rows[3], bytes[3]);
	return lp_validate(m);
}

static int encode(struct lp_model *m, uint8_t *buf)
{
	struct lp_header *h = (void *)buf;
	const void *rows[] = {m->parts, m->ext, m->groups, &m->dev};
	unsigned int counts[] = {m->np, m->ne, m->ng, 1};
	unsigned int pos = 0;

	memcpy(buf, m->header, sizeof(m->header));
	for (unsigned int i = 0; i < 4; i++) {
		size_t n = (size_t)counts[i] * h->table[i].stride;

		if (n > m->g.capacity - h->size - pos)
			return ENOSPC;
		h->table[i].offset = pos;
		h->table[i].count = counts[i];
		memcpy(buf + h->size + pos, rows[i], n);
		pos += n;
	}
	h->bytes = pos;
	memset(h->hash, 0, 32);
	uint8_t digest[32];
	if (mbedtls_sha256(buf + h->size, pos, h->table_hash, 0) ||
	    mbedtls_sha256(buf, h->size, digest, 0))
		return EIO;
	memcpy(h->hash, digest, 32);
	return 0;
}

static uint64_t offset(const struct lp_geometry *g, unsigned int slot, int backup)
{
	return LP_BASE + (slot + backup * g->slots) * (uint64_t)g->capacity;
}

static int read_slot(int fd, struct lp_model *m, unsigned int slot, uint8_t *copies)
{
	int rc = EINVAL;
	for (int i = 0; i < 2; i++) {
		uint8_t *p = copies + i * m->g.capacity;
		int err = image_io(fd, offset(&m->g, slot, i), p, m->g.capacity, 0);

		if (err)
			return err;
		if (rc) {
			release(m);
			rc = decode(m, p);
			if (rc == ENOMEM)
				return rc;
		}
	}
	return rc;
}

static int store(int fd, uint64_t at, uint8_t *buf, size_t n, uint8_t *check)
{
	int rc = image_io(fd, at, buf, n, 1);

	if (!rc && fsync(fd))
		rc = errno;
	if (!rc)
		rc = image_io(fd, at, check, n, 0);
	return !rc && memcmp(buf, check, n) ? EIO : rc;
}

static int commit_slot(int fd, struct lp_model *m, unsigned int slot, uint8_t *copies)
{
	unsigned int n = m->g.capacity;
	uint8_t *next = calloc(2, n);
	int rc;

	if (!next)
		return ENOMEM;
	rc = encode(m, next);
	for (int i = 1; !rc && i >= 0; i--) {
		rc = store(fd, offset(&m->g, slot, i), next, n, next + n);
		if (rc) {
			for (int k = i; k <= 1; k++)
				if (store(fd, offset(&m->g, slot, k), copies + k * n, n, next + n))
					rc = EIO;
			break;
		}
	}
	free(next);
	return rc;
}

int android_super(int fd, const struct lp_request *r)
{
	struct lp_model m = {0};
	struct lp_used used = {0};
	uint8_t *copies = NULL;
	int rc;

	if (!r || (r->action != LP_LIST && geteuid()))
		return r ? EPERM : EINVAL;
	rc = image_size(fd, &m.medium, 1);
	if (!rc)
		rc = geometry(fd, &m);
	if (rc)
		return rc;
	if (r->slot >= m.g.slots)
		return EINVAL;
	copies = malloc(2 * m.g.capacity);
	if (!copies)
		return ENOMEM;
	/* Each other slot may still boot from its own physical extents. */
	for (unsigned int i = 0; r->action == LP_RESIZE && i < m.g.slots; i++) {
		if (i == r->slot)
			continue;
		rc = read_slot(fd, &m, i, copies);
		if (!rc)
			rc = lp_reserve(&m, &used);
		if (rc)
			goto done;
		release(&m);
	}
	rc = read_slot(fd, &m, r->slot, copies);
	if (!rc)
		rc = lp_edit(&m, r, &used);
	if (!rc && r->action != LP_LIST)
		rc = lp_validate(&m);
	if (!rc && r->action != LP_LIST)
		rc = commit_slot(fd, &m, r->slot, copies);
done:
	release(&m);
	free(copies);
	free(used.v);
	return rc;
}
