/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "lp.h"
#include "io.h"
#include <install/block-target.h>
#include <install-partition.h>
#include <writer.h>
#include <mbedtls/sha256.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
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
			LP_FAIL("geometry bounds", EINVAL);
		if (valid.magic && memcmp(&valid, &g, sizeof(g)))
			return EBADMSG;
		valid = g;
	}
	m->g = valid;
	if (!valid.magic)
		LP_FAIL("geometry", EBADMSG);
	return 0;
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

	if (h->magic != 0x414c5030)
		LP_FAIL("metadata magic", EBADMSG);
	if (h->major != 10 || h->minor > 2)
		LP_FAIL("metadata version", EBADMSG);
	if (h->size != (h->minor == 2 ? 256 : sizeof(*h)))
		LP_FAIL("metadata header size", EBADMSG);
	if (h->bytes > m->g.capacity - h->size)
		LP_FAIL("metadata bytes", EBADMSG);
	if (checksum(buf, h->size, h->hash))
		LP_FAIL("metadata header checksum", EBADMSG);
	if (mbedtls_sha256(buf + h->size, h->bytes, hash, 0) ||
	    memcmp(hash, h->table_hash, 32))
		LP_FAIL("metadata table hash", EBADMSG);
	if (h->table[3].count != 1)
		LP_FAIL("device table count", ENOTSUP);
	for (unsigned int i = 0; i < 4; i++) {
		struct lp_table t = h->table[i];

		if (t.stride != widths[i])
			LP_FAIL("metadata table stride", EINVAL);
		if (t.offset > h->bytes)
			LP_FAIL("metadata table offset", EINVAL);
		if (t.count > (h->bytes - t.offset) / t.stride)
			LP_FAIL("metadata table count", EINVAL);
		rows[i] = buf + h->size + t.offset;
		bytes[i] = t.count * t.stride;
		for (unsigned int j = 0; j < i; j++)
			if (bytes[i] && bytes[j] && rows[i] < rows[j] + bytes[j] &&
			    rows[j] < rows[i] + bytes[i])
				LP_FAIL("metadata table overlap", EINVAL);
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

static int store_direct(int fd, uint64_t at, uint8_t *buf, size_t n,
			uint8_t *check)
{
	int rc = image_io(fd, at, buf, n, 1);

	if (!rc && fsync(fd))
		rc = errno;
	if (!rc)
		rc = image_io(fd, at, check, n, 0);
	return !rc && memcmp(buf, check, n) ? EIO : rc;
}

static int writer_error(install_writer_status status)
{
	switch (status) {
	case INSTALL_WRITER_POLICY:
		return EPERM;
	case INSTALL_WRITER_INVALID:
	case INSTALL_WRITER_BOUNDS:
		return EINVAL;
	case INSTALL_WRITER_ROLLBACK_FAILED:
		return EIO;
	default:
		return EIO;
	}
}

static int store_block(int fd, uint64_t at, uint8_t *buf, size_t n,
			       uint8_t *check, const struct lp_request *r)
{
	char source_name[] = "/tmp/android-super.XXXXXX";
	char target_name[32];
	install_writer_options options = {0};
	install_writer_result result;
	int source, rc;

	source = mkstemp(source_name);
	if (source < 0)
		return errno;
	unlink(source_name);
	rc = image_io(source, 0, buf, n, 1);
	if (!rc && fsync(source))
		rc = errno;
	if (!rc && snprintf(target_name, sizeof(target_name), "/proc/self/fd/%d", fd) < 0)
		rc = EINVAL;
	if (!rc) {
		options.source_fd = source;
		options.target_path = target_name;
		options.offset = at;
		options.have_source_length = true;
		options.source_length = n;
		options.verify_readback = true;
		options.unique_guids = r->deny_guids;
		options.unique_guid_count = r->deny_guid_count;
		options.authorization = r->authorization;
		if (install_writer_run(&options, &result) != INSTALL_WRITER_OK)
			rc = writer_error(result.status);
	}
	if (!rc)
		rc = image_io(fd, at, check, n, 0);
	if (close(source) && !rc)
		rc = errno;
	return rc;
}

static int store(int fd, uint64_t at, uint8_t *buf, size_t n, uint8_t *check,
		 const struct lp_request *r)
{
	struct stat st;

	if (fstat(fd, &st))
		return errno;
	if (S_ISBLK(st.st_mode))
		return store_block(fd, at, buf, n, check, r);
	return store_direct(fd, at, buf, n, check);
}

static int commit_slot(int fd, struct lp_model *m, unsigned int slot,
			       uint8_t *copies, const struct lp_request *r)
{
	unsigned int n = m->g.capacity;
	uint8_t *next = calloc(2, n);
	int rc;

	if (!next)
		return ENOMEM;
	rc = encode(m, next);
	for (int i = 1; !rc && i >= 0; i--) {
		rc = store(fd, offset(&m->g, slot, i), next, n, next + n, r);
		if (rc) {
			for (int k = i; k <= 1; k++)
				if (store(fd, offset(&m->g, slot, k), copies + k * n, n,
					  next + n, r))
					rc = EIO;
			break;
		}
	}
	free(next);
	return rc;
}

static int target_policy(int fd, const struct lp_request *r)
{
	struct stat st;
	install_block_target_info info;
	install_partition_identity identity;
	install_partition_guid_set deny;

	if (fstat(fd, &st))
		return errno;
	if (!S_ISBLK(st.st_mode))
		return S_ISREG(st.st_mode) ? 0 : EPERM;
	if (ioctl(fd, INSTALL_BLOCK_QUERY, &info) < 0 ||
	    info.version != INSTALL_BLOCK_QUERY_VERSION ||
	    !(info.flags & INSTALL_BLOCK_TARGET_HAS_PARENT) ||
	    (info.flags & INSTALL_BLOCK_TARGET_READ_ONLY))
		return EPERM;
	identity = (install_partition_identity){
		.label = info.label,
		.label_length = strnlen(info.label, sizeof(info.label)),
		.has_parent = true,
		.type_guid = info.type_guid,
		.unique_guid = info.unique_guid,
	};
	deny = (install_partition_guid_set){
		.guids = r->deny_guids,
		.count = r->deny_guid_count,
	};
	return install_partition_check_authorized(&identity, &deny,
						 r->authorization) < 0 ? EPERM : 0;
}

int android_super(int fd, const struct lp_request *r)
{
	struct lp_model m = {0};
	struct lp_used used = {0};
	uint8_t *copies = NULL;
	int rc;

	if (!r)
		return EINVAL;
	int write = r->action != LP_LIST && r->action != LP_GET_SIZE;
	if (write) {
		if (geteuid())
			return EPERM;
		rc = target_policy(fd, r);
		if (rc)
			return rc;
	}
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
	for (unsigned int i = 0; (r->action == LP_RESIZE ||
	     (r->action == LP_ADD && r->bytes)) && i < m.g.slots; i++) {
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
	if (!rc && write)
		rc = lp_validate(&m);
	if (!rc && write)
		rc = commit_slot(fd, &m, r->slot, copies, r);
done:
	release(&m);
	free(copies);
	free(used.v);
	return rc;
}
