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
#define IMAGED_CLIENTS_MAX 32U
/* A client that has not finished its request by then is dropped. */
#define IMAGED_CLIENT_TIMEOUT_MS 2000U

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
	int(*decode)(void*opaque,const struct imaged_request*request,gui_image*image);
	void*opaque;
}imaged_source;

typedef struct imaged_entry{
	uint32_t type;
	uint32_t size;
	char name[IMAGED_NAME_MAX];
	imaged_stamp stamp;
	struct imaged_reply reply;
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
/* Removes every segment the cache still owns. */
extern void imaged_cache_destroy(imaged_cache*cache);
/* Fills reply for a request; reply->error carries the failure. Returns 0 or -1. */
extern int imaged_cache_lookup(imaged_cache*cache,const struct imaged_request*request,struct imaged_reply*reply);
extern void imaged_cache_stats(const imaged_cache*cache,struct imaged_stats*stats);

/* Copy decoded pixels into a new segment, or remove one. */
extern int imaged_publish(const gui_image*image,struct imaged_reply*reply);
extern void imaged_withdraw(int32_t segment);

/* A listening socket at path; an existing socket that still answers is EADDRINUSE. */
extern int imaged_listen(const char*path);
/* Answer requests on listen_fd until *stop is set. */
extern int imaged_serve_socket(int listen_fd,imaged_cache*cache,volatile sig_atomic_t*stop);
/* imaged_listen() and imaged_serve_socket(), removing the socket afterwards. */
extern int imaged_serve(const char*socket_path,imaged_cache*cache,volatile sig_atomic_t*stop);

#endif
