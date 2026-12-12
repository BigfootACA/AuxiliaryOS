/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "lp.h"
#include <install-partition.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int compare_start(const void *a, const void *b)
{
	const struct lp_interval *x = a, *y = b;

	return x->start < y->start ? -1 : x->start > y->start;
}

int lp_reserve(const struct lp_model *m, struct lp_used *used)
{
	if (!m->ne)
		return 0;
	struct lp_interval *v = realloc(used->v, (used->n + m->ne) * sizeof(*v));

	if (!v)
		return ENOMEM;
	used->v = v;
	for (unsigned int i = 0; i < m->ne; i++) {
		struct lp_extent e = m->ext[i];

		if (!e.type)
			v[used->n++] = (struct lp_interval){e.sector, e.sector + e.count};
	}
	return 0;
}

static int name_ok(const char *name, size_t n)
{
	if (!n || n > LP_NAME)
		return 0;
	for (size_t i = 0; i < n; i++) {
		char c = name[i];

		if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
		    !(c >= '0' && c <= '9') && c != '_')
			return 0;
	}
	return 1;
}

static uint64_t sectors(const struct lp_model *m, const struct lp_part *p)
{
	uint64_t total = 0;
	for (unsigned int i = 0; i < p->count; i++)
		total += m->ext[p->first + i].count;
	return total;
}

int lp_validate(struct lp_model *m)
{
	const struct lp_device *d = &m->dev;
	struct lp_used used = {0};
	unsigned int cursor = 0;
	int rc;

	if (d->bytes > m->medium || d->bytes % 512 || d->first > d->bytes / 512 ||
	    d->first * 512 < LP_BASE + 2ULL * m->g.capacity * m->g.slots ||
	    d->align % 512 || d->offset % 512 || (d->flags & ~1U) || !m->ng)
		LP_FAIL("device size", EINVAL);
	if (m->np > 4096 || m->ng > 4096)
		return E2BIG;
	for (unsigned int i = 0; i < m->ng; i++) {
		const struct lp_group *g = &m->groups[i];

		if (!name_ok(g->name, strnlen(g->name, LP_NAME)) || g->flags & ~1U)
			LP_FAIL("group metadata", EINVAL);
		for (unsigned int j = 0; j < i; j++)
			if (!strncmp(g->name, m->groups[j].name, LP_NAME))
				LP_FAIL("duplicate group", EINVAL);
	}
	for (unsigned int i = 0; i < m->np; i++) {
		struct lp_part *p = m->parts + i;
		uint64_t bytes = 0;

		if (p->group >= m->ng || p->flags & ~15U ||
		    !name_ok(p->name, strnlen(p->name, LP_NAME)))
			LP_FAIL("partition metadata", EINVAL);
		for (unsigned int j = 0; j < i; j++)
			if (!strncmp(p->name, m->parts[j].name, LP_NAME))
				LP_FAIL("duplicate partition", EINVAL);
		/* AOSP's builder exports each partition's extents in table order. */
		if ((p->count && p->first != cursor) || p->count > m->ne - cursor)
			return ENOTSUP;
		p->first = cursor;
		for (unsigned int j = 0; j < p->count; j++) {
			struct lp_extent e = m->ext[cursor++];

			if (!e.count || e.count > (UINT64_MAX - bytes) / 512 || e.type > 1 ||
			    e.source || (e.type && e.sector))
				LP_FAIL("extent metadata", EINVAL);
			bytes += e.count * 512;
			if (!e.type && (e.sector < d->first || e.sector > d->bytes / 512 ||
			    e.count > d->bytes / 512 - e.sector))
				LP_FAIL("extent device bounds", EINVAL);
		}
		if (bytes % m->g.block)
			LP_FAIL("extent block alignment", EINVAL);
	}
	if (cursor != m->ne)
		return EINVAL;
	for (unsigned int i = 0; i < m->ng; i++) {
		uint64_t n = 0;
		for (unsigned int j = 0; j < m->np; j++) {
			if (m->parts[j].group != i)
				continue;
			uint64_t b = sectors(m, m->parts + j) * 512;
			if (b > UINT64_MAX - n)
				return EOVERFLOW;
			n += b;
		}
		if (m->groups[i].bytes && n > m->groups[i].bytes)
			return ENOSPC;
	}
	rc = lp_reserve(m, &used);
	if (!rc && used.n) {
		qsort(used.v, used.n, sizeof(*used.v), compare_start);
		for (size_t i = 1; i < used.n; i++)
			if (used.v[i].start < used.v[i - 1].end)
				rc = EINVAL;
	}
	free(used.v);
	return rc;
}

static void resolved(char out[LP_NAME + 3], const char *raw, int suffixed,
		     unsigned int slot)
{
	size_t n = strnlen(raw, LP_NAME);

	memcpy(out, raw, n);
	if (suffixed) {
		out[n++] = '_';
		out[n++] = 'a' + slot;
	}
	out[n] = 0;
}

static int insert_extent(struct lp_model *m, unsigned int index, uint64_t pos, uint64_t n)
{
	struct lp_part *p = m->parts + index;
	unsigned int at = p->first + p->count;
	struct lp_extent *v = realloc(m->ext, (m->ne + 1) * sizeof(*v));

	if (!v)
		return ENOMEM;
	m->ext = v;
	memmove(v + at + 1, v + at, (m->ne - at) * sizeof(*v));
	v[at] = (struct lp_extent){.count = n, .sector = pos};
	m->ne++;
	p->count++;
	for (unsigned int j = index + 1; j < m->np; j++)
		m->parts[j].first++;
	return 0;
}

static void shrink(struct lp_model *m, unsigned int index, uint64_t left)
{
	struct lp_part *p = m->parts + index;
	unsigned int keep = 0;

	while (left) {
		struct lp_extent *e = m->ext + p->first + keep++;

		if (left < e->count)
			e->count = left;
		left -= e->count;
	}
	unsigned int drop = p->count - keep, end = p->first + p->count;
	memmove(m->ext + end - drop, m->ext + end, (m->ne - end) * sizeof(*m->ext));
	m->ne -= drop;
	p->count = keep;
	for (unsigned int j = index + 1; j < m->np; j++)
		m->parts[j].first -= drop;
}

static int resize(struct lp_model *m, unsigned int index, uint64_t bytes, struct lp_used *used)
{
	uint64_t old = sectors(m, m->parts + index), need = bytes / 512;
	uint64_t pos = m->dev.first, limit = m->dev.bytes / 512;
	uint64_t align = m->dev.align ? m->dev.align / 512 : m->g.block / 512;
	int rc;

	if (bytes % m->g.block)
		return EINVAL;
	if (need <= old) {
		shrink(m, index, need);
		return 0;
	}
	need -= old;
	rc = lp_reserve(m, used);
	if (rc)
		return rc;
	if (used->n)
		qsort(used->v, used->n, sizeof(*used->v), compare_start);
	for (size_t i = 0; i <= used->n && need; i++) {
		uint64_t end = i < used->n ? used->v[i].start : limit;
		uint64_t aligned = (pos + align - 1) / align * align;

		if (end > limit)
			end = limit;
		if (aligned < end) {
			uint64_t n = end - aligned;
			n -= n % (m->g.block / 512);
			if (n > need)
				n = need;
			if (n) {
				rc = insert_extent(m, index, aligned, n);
				if (rc)
					return rc;
				need -= n;
			}
		}
		if (i < used->n && used->v[i].end > pos)
			pos = used->v[i].end;
	}
	return need ? ENOSPC : 0;
}

int lp_edit(struct lp_model *m, const struct lp_request *r, struct lp_used *used)
{
	int part = -1, group = -1;
	const char *group_name = r->action == LP_ADD ? r->group : r->name;
	char name[LP_NAME + 3];

	for (unsigned int i = 0; i < m->ng; i++) {
		resolved(name, m->groups[i].name, m->groups[i].flags & 1, r->slot);
		if (group_name && !strcmp(name, group_name))
			group = i;
		if (r->action == LP_LIST && r->output)
			fprintf(r->output, "group %s %llu\n", name,
				(unsigned long long)m->groups[i].bytes);
	}
	for (unsigned int i = 0; i < m->np; i++) {
		resolved(name, m->parts[i].name, m->parts[i].flags & 2, r->slot);
		if (r->name && !strcmp(name, r->name))
			part = i;
		if (r->action == LP_LIST && r->output)
			fprintf(r->output, "partition %s %llu group %.*s\n", name,
				(unsigned long long)(512 * sectors(m, m->parts + i)),
				LP_NAME, m->groups[m->parts[i].group].name);
	}
	if (r->action == LP_LIST)
		return 0;
	if (!r->name)
		return EINVAL;
	if (r->action == LP_GET_SIZE) {
		if (!r->result_bytes)
			return EINVAL;
		if (part < 0)
			return ENOENT;
		*r->result_bytes = sectors(m, m->parts + part) * 512;
		return 0;
	}
	if (install_partition_classify(r->name, strlen(r->name), NULL) !=
	    INSTALL_PARTITION_NORMAL)
		return EPERM;
	if ((r->action == LP_ADD || r->action == LP_ADD_GROUP) &&
	    !name_ok(r->name, strlen(r->name)))
		return EINVAL;
	if ((m->header[128] & 2) && ((struct lp_header *)m->header)->minor == 2)
		return EBUSY;
	switch (r->action) {
	case LP_ADD_GROUP:
		if (group >= 0)
			return EEXIST;
		{
			struct lp_group *groups = realloc(m->groups,
				(m->ng + 1) * sizeof(*m->groups));
			if (!groups)
				return ENOMEM;
			m->groups = groups;
		}
		m->groups[m->ng] = (struct lp_group){.bytes = r->bytes};
		memcpy(m->groups[m->ng++].name, r->name, strlen(r->name));
		return 0;
	case LP_RESIZE_GROUP:
		if (group < 0)
			return ENOENT;
		m->groups[group].bytes = r->bytes;
		return 0;
	case LP_REMOVE_GROUP:
		if (group < 0)
			return ENOENT;
		if (!strcmp(r->name, "default"))
			return EPERM;
		for (unsigned int i = 0; i < m->np; i++) {
			if (m->parts[i].group == (unsigned int)group)
				return EBUSY;
			if (m->parts[i].group > (unsigned int)group)
				m->parts[i].group--;
		}
		memmove(m->groups + group, m->groups + group + 1,
			(--m->ng - group) * sizeof(*m->groups));
		return 0;
	case LP_ADD:
		if (part >= 0)
			return EEXIST;
		if (group < 0)
			return ENOENT;
		{
			struct lp_part *parts = realloc(m->parts,
				(m->np + 1) * sizeof(*m->parts));
			if (!parts)
				return ENOMEM;
			m->parts = parts;
		}
		m->parts[m->np] = (struct lp_part){.group = group, .first = m->ne};
		memcpy(m->parts[m->np++].name, r->name, strlen(r->name));
		return r->bytes ? resize(m, m->np - 1, r->bytes, used) : 0;
	case LP_REMOVE:
		if (part < 0)
			return ENOENT;
		shrink(m, part, 0);
		memmove(m->parts + part, m->parts + part + 1,
			(--m->np - part) * sizeof(*m->parts));
		return 0;
	case LP_RESIZE:
		return part < 0 ? ENOENT : resize(m, part, r->bytes, used);
	default:
		return EINVAL;
	}
}
