/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ANDROID_LP_H
#define ANDROID_LP_H
#include "android-images.h"
#include <stdlib.h>
#include <string.h>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error liblp disk fields require a little endian target
#endif
#define LP_PACKED __attribute__((packed))
#define LP_BASE 12288U
#define LP_LIMIT (1024U * 1024U)
#define LP_NAME 36
#ifdef CONFIG_SELFTEST
static inline int lp_check_disabled(const char *name)
{
	const char *disabled = getenv("LP_TEST_DISABLE_CHECK");

	return disabled && !strcmp(disabled, name);
}

static inline void lp_reject(const char *name)
{
	fprintf(stderr, "lp reject: %s\n", name);
}

#define LP_FAIL(name, error) do { \
	if (lp_check_disabled(name)) { \
		fprintf(stderr, "lp check disabled: %s\n", name); \
	} else { \
		lp_reject(name); \
		return (error); \
	} \
} while (0)
#else
#define LP_FAIL(name, error) return (error)
#endif
struct LP_PACKED lp_geometry {
	uint32_t magic, size;
	uint8_t hash[32];
	uint32_t capacity, slots, block;
};
struct LP_PACKED lp_table { uint32_t offset, count, stride; };
struct LP_PACKED lp_header {
	uint32_t magic;
	uint16_t major, minor;
	uint32_t size;
	uint8_t hash[32];
	uint32_t bytes;
	uint8_t table_hash[32];
	struct lp_table table[4];
};
struct LP_PACKED lp_part {
	char name[LP_NAME];
	uint32_t flags, first, count, group;
};
struct LP_PACKED lp_extent {
	uint64_t count;
	uint32_t type;
	uint64_t sector;
	uint32_t source;
};
struct LP_PACKED lp_group {
	char name[LP_NAME];
	uint32_t flags;
	uint64_t bytes;
};
struct LP_PACKED lp_device {
	uint64_t first;
	uint32_t align, offset;
	uint64_t bytes;
	char name[LP_NAME];
	uint32_t flags;
};
struct lp_model {
	struct lp_geometry g;
	uint64_t medium;
	uint8_t header[256];
	struct lp_part *parts;
	struct lp_extent *ext;
	struct lp_group *groups;
	struct lp_device dev;
	unsigned int np, ne, ng;
};
struct lp_interval { uint64_t start, end; };
struct lp_used {
	struct lp_interval *v;
	size_t n;
};
int lp_validate(struct lp_model *m);
int lp_reserve(const struct lp_model *m, struct lp_used *used);
int lp_edit(struct lp_model *m, const struct lp_request *r, struct lp_used *used);
#endif
