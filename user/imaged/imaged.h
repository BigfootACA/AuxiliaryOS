/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_IMAGED_H
#define AUXILIARYOS_IMAGED_H

#include<gui/image.h>
#include<gui/image-protocol.h>
#include<signal.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define IMAGED_CACHE_ENTRIES_DEFAULT 256U
#define IMAGED_CACHE_BUDGET_DEFAULT (128U*1024U*1024U)
#define IMAGED_ERROR "org.auxiliaryos.images.Error."

typedef struct imaged_stamp{
	uint64_t modified_ns;
	uint64_t size;
}imaged_stamp;

/*
 * Where pixels come from. stamp() identifies the current version of what a
 * request names, so an edited file is decoded again; decode() produces it.
 * The selftest substitutes its own source.
 */
typedef struct imaged_source{
	int(*stamp)(void*opaque,const struct imaged_request*request,imaged_stamp*stamp);
	int(*decode)(void*opaque,const struct imaged_request*request,gui_image_animation*image);
	void*opaque;
}imaged_source;

/* Published pixels: one sealed memfd of all frames, ARGB8888 rows of stride bytes. */
typedef struct imaged_image{
	int fd;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint64_t bytes;
	uint32_t frame_count;
	uint32_t loop_count;
	uint64_t duration_ms;
	image_frame*frames;
}imaged_image;

typedef struct imaged_entry{
	uint32_t type;
	uint32_t size;
	bool animate;
	char name[IMAGED_NAME_MAX];
	imaged_stamp stamp;
	imaged_image image;
	uint64_t used;
}imaged_entry;

typedef struct imaged_cache{
	imaged_entry*entries;
	size_t count;
	size_t capacity;
	uint64_t budget;
	uint64_t bytes;
	uint64_t tick;
	struct imaged_stats stats;
	imaged_source source;
}imaged_cache;

extern const imaged_source imaged_default_source;

extern int imaged_cache_init(imaged_cache*cache,size_t capacity,uint64_t budget,const imaged_source*source);
/* Closes every image the cache still holds. */
extern void imaged_cache_destroy(imaged_cache*cache);
/*
 * The cached image for a request, decoded first when it is not cached:
 * 0, or -1 and errno. The descriptor stays the cache's, valid until the
 * next lookup may evict it.
 */
extern int imaged_cache_lookup(imaged_cache*cache,const struct imaged_request*request,imaged_image*image);
extern void imaged_cache_stats(const imaged_cache*cache,struct imaged_stats*stats);

/* Copy decoded pixels into a new sealed memfd, or close one. */
extern int imaged_publish(const gui_image_animation*image,imaged_image*published);
extern void imaged_withdraw(imaged_image*image);

/* The methods at path on bus, answered from cache: 0, or -1 and errno, EEXIST for a path served already. */
extern int imaged_open(int bus,const char*path,imaged_cache*cache);
/* A bus of its own serving path until *stop is set. */
extern int imaged_serve(const char*path,imaged_cache*cache,volatile sig_atomic_t*stop);

#endif
