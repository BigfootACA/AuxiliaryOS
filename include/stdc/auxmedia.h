/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUXMEDIA_H
#define _AUXMEDIA_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<kernel/media/ring.h>

typedef struct aux_media_session{
	int bus,ring_fd;
	char path[192];
	void*ring;
	size_t ring_size;
	aux_media_ring_hdr*hdr;
	uint32_t generation;
}aux_media_session;

extern int aux_media_open(aux_media_session*session,const char*device,
	const char*codec,const char*direction,uint32_t width,uint32_t height);
extern int aux_media_ring_fd_validate(int fd,size_t ring_size);
extern int aux_media_ring_validate(const aux_media_ring_hdr*hdr,
	size_t ring_size);
extern int aux_media_configure(aux_media_session*session,uint32_t generation);
extern int aux_media_register(aux_media_session*session,uint16_t index,
	const char*role,int fd,uint64_t size);
extern int aux_media_unregister(aux_media_session*session,uint16_t index);
extern int aux_media_submit(aux_media_session*session,
	const aux_media_sqe*sqe);
extern bool aux_media_completion_pending(const aux_media_session*session,
	uint64_t user_data,uint32_t flags);
extern int aux_media_wait(aux_media_session*session,aux_media_cqe*cqe,
	int timeout_ms);
extern void aux_media_close(aux_media_session*session);

#endif
