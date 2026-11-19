/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "abootimg-image.h"
#include "../atomic-write.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct section_field {
	const char *name;
	unsigned int offset;
};

static const struct section_field boot[] = {
	{"kernel", 8}, {"ramdisk", 12}, {"signature", 1580}
};
static const struct section_field vendor[] = {
	{"ramdisk", 24}, {"dtb", 2100}, {"ramdisk-table", 2112}, {"bootconfig", 2124}
};

struct layout {
	const struct section_field *fields;
	unsigned int count, page, header;
};

static uint32_t word(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	       (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static size_t rounded(size_t n, unsigned int page)
{
	return (n + page - 1) & ~(size_t)(page - 1);
}

static int parse(const uint8_t *p, size_t size, struct layout *l)
{
	unsigned int version, declared;

	if (size < 44)
		return EINVAL;
	if (!memcmp(p, "ANDROID!", 8)) {
		version = word(p + 40);
		l->page = 4096;
		l->header = version == 3 ? 1580 : 1584;
		l->fields = boot;
		l->count = version == 3 ? 2 : 3;
		declared = word(p + 20);
	} else if (!memcmp(p, "VNDRBOOT", 8)) {
		if (size < 2112)
			return EINVAL;
		version = word(p + 8);
		l->page = word(p + 12);
		l->header = version == 3 ? 2112 : 2128;
		l->fields = vendor;
		l->count = version == 3 ? 2 : 4;
		declared = word(p + 2096);
	} else {
		return ENOTSUP;
	}
	if (version != 3 && version != 4)
		return ENOTSUP;
	if (!abootimg_page_size_valid(l->page) || declared != l->header ||
	    size < l->header)
		return EINVAL;
	return 0;
}

static int part_file(const char *dir, const char *name,
		     abootimg_section *part, bool write_part)
{
	char *path;
	size_t len = strlen(dir) + strlen(name) + 2;
	int rc;

	path = malloc(len);
	if (!path)
		return ENOMEM;
	snprintf(path, len, "%s/%s", dir, name);
	rc = write_part ? user_atomic_write(path, part->data, part->size) :
	     abootimg_section_load(part, path, NULL, 0);
	free(path);
	return rc < 0 ? errno : 0;
}

static int check_table(const struct layout *l, const uint8_t *header,
		       const abootimg_section *parts)
{
	if (l->fields == vendor && l->count == 4) {
		uint32_t rows = word(header + 2116), stride = word(header + 2120);
		const uint8_t *entry = parts[2].data;

		if ((rows && stride < 108) || (uint64_t)rows * stride != parts[2].size)
			return EINVAL;
		for (uint32_t i = 0; i < rows; i++, entry += stride)
			if ((uint64_t)word(entry + 4) + word(entry) > parts[0].size)
				return EINVAL;
	}
	return 0;
}

int abootimg_modern_unpack(const char *path, const char *dir)
{
	abootimg_section src = {0}, parts[4] = {0}, header;
	struct layout l;
	size_t pos;
	int rc;

	if (abootimg_section_load(&src, path, NULL, 0) < 0)
		return errno;
	rc = parse(src.data, src.size, &l);
	if (rc)
		goto done;
	pos = rounded(l.header, l.page);
	header = (abootimg_section){src.data, pos};
	for (unsigned int i = 0; i < l.count; i++) {
		size_t n = word(src.data + l.fields[i].offset);

		if (pos > src.size || n > src.size - pos) {
			rc = EINVAL;
			goto done;
		}
		parts[i] = (abootimg_section){src.data + pos, n};
		pos += rounded(n, l.page);
	}
	if (pos != src.size) {
		rc = ENOTSUP;
		goto done;
	}
	rc = check_table(&l, src.data, parts);
	if (!rc)
		rc = part_file(dir, "header", &header, true);
	for (unsigned int i = 0; !rc && i < l.count; i++)
		rc = part_file(dir, l.fields[i].name, &parts[i], true);
done:
	abootimg_section_clear(&src);
	return rc;
}

int abootimg_modern_repack(const char *dir, const char *path)
{
	abootimg_section header = {0}, parts[4] = {0};
	uint8_t *out = NULL;
	struct layout l;
	size_t size, pos;
	int rc = part_file(dir, "header", &header, false);

	if (!rc)
		rc = parse(header.data, header.size, &l);
	if (rc)
		goto done;
	size = rounded(l.header, l.page);
	if (header.size != size) {
		rc = EINVAL;
		goto done;
	}
	for (unsigned int i = 0; i < l.count; i++) {
		rc = part_file(dir, l.fields[i].name, &parts[i], false);
		if (rc)
			goto done;
		size += rounded(parts[i].size, l.page);
		if (size > ABOOTIMG_FILE_MAX) {
			rc = EFBIG;
			goto done;
		}
		for (unsigned int j = 0; j < 4; j++)
			header.data[l.fields[i].offset + j] = parts[i].size >> (j * 8);
	}
	rc = check_table(&l, header.data, parts);
	if (rc)
		goto done;
	out = calloc(1, size);
	if (!out) {
		rc = ENOMEM;
		goto done;
	}
	memcpy(out, header.data, header.size);
	pos = header.size;
	for (unsigned int i = 0; i < l.count; i++) {
		if (parts[i].size)
			memcpy(out + pos, parts[i].data, parts[i].size);
		pos += rounded(parts[i].size, l.page);
	}
	if (user_atomic_write(path, out, size) < 0)
		rc = errno;
done:
	free(out);
	abootimg_section_clear(&header);
	for (unsigned int i = 0; i < 4; i++)
		abootimg_section_clear(&parts[i]);
	return rc;
}
