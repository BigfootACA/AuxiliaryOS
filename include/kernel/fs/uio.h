/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_FS_UIO_H
#define _KERNEL_FS_UIO_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/uio.h>

#ifdef __cplusplus
extern "C"{
#endif

struct mm_struct;
struct bio_vec;
struct kvec{
	void*iov_base;
	size_t iov_len;
};

enum iter_type{ITER_UBUF,ITER_IOVEC,ITER_KVEC,ITER_BVEC};
#define ITER_DEST 0
#define ITER_SOURCE 1

/* Vectors are imported kernel metadata; buffers and mm are borrowed. */
struct iov_iter{
	enum iter_type iter_type;
	bool data_source;
	size_t iov_offset,count,nr_segs;
	struct mm_struct*mm;
	union{
		void*ubuf;
		const struct iovec*iov;
		const struct kvec*kvec;
		const struct bio_vec*bvec;
	};
};

extern void iov_iter_ubuf(struct iov_iter*i,unsigned direction,void*buffer,size_t count);
extern void iov_iter_init(struct iov_iter*i,unsigned direction,
	const struct iovec*vec,size_t segments,size_t count);
extern void iov_iter_kvec(struct iov_iter*i,unsigned direction,
	const struct kvec*vec,size_t segments,size_t count);
/* BVEC uses the block layer's linear-mapped data/len representation. */
extern void iov_iter_bvec(struct iov_iter*i,unsigned direction,
	const struct bio_vec*vec,size_t segments,size_t count);
extern void iov_iter_advance(struct iov_iter*i,size_t bytes);
extern size_t copy_to_iter(const void*buffer,size_t bytes,struct iov_iter*i);
extern size_t copy_from_iter(void*buffer,size_t bytes,struct iov_iter*i);
/* Return bytes not faulted, without changing the iterator or buffer data. */
/* User requests beyond count remain unfaulted; kernel iterators return zero. */
extern size_t fault_in_iov_iter_readable(const struct iov_iter*i,size_t bytes);
extern size_t fault_in_iov_iter_writeable(const struct iov_iter*i,size_t bytes);

static inline size_t iov_iter_count(const struct iov_iter*iter){return iter->count;}

#ifdef __cplusplus
}
#endif
#endif
