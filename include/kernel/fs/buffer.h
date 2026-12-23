/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_FS_BUFFER_H
#define _KERNEL_FS_BUFFER_H
#include<kernel/mm/filemap.h>
#include<kernel/core/errseq.h>
#include<kernel/storage/block.h>
#include<kernel/task/workqueue.h>

/*
 * Buffered logical-block I/O. These names resemble Linux buffer-head APIs
 * but do not mirror their contracts: blocks are slices of an order-0 folio
 * in a per-root-disk address_space, generation checks guard media changes,
 * and writeback admission is charged per mount.
 */
struct mbuf{
	folio*page;
	gendisk*disk;
	sector_t sector;
	unsigned offset,size;
};

/* A mount owns this reference until its final sync and claim release. */
struct buffer_writeback{
	gendisk*disk;
	mutex*lock;
	void*holder;
	uint64_t generation,diskseq,split,capacity;
	unsigned dirtied,dirty_limit,retry_ms;
	bool synchronous,closing,shutdown,failure_logged;
	list mapping_node;
	bool mapping_registered;
	delayed_work work;
	errseq_t error,since;
	bool pending;
	const bool*read_only;
	/* Notify a detached filesystem when a real writeback event occurs. */
	void(*release_event)(void*context);
	void*release_context;
};

extern int bdev_mapping_get(gendisk*d);
extern bool bdev_has_buffers(gendisk*d);
extern void bdev_mapping_put(gendisk*d);
extern void bdev_written(bio*b);
extern void buffer_release_retry(gendisk*d);
extern void buffer_written_flush(gendisk*d);
/* Blocks still dirty in every volume of the whole disk under d. */
extern unsigned buffer_dirty_count(gendisk*d);
/* Success holds a folio pin, its sleep lock, and a stable medium until brelse. */
extern int sb_bread(gendisk*d,uint64_t generation,sector_t sector,struct mbuf*b);
/* A getblk writer initializes the entire logical block before brelse(). */
extern int sb_getblk(gendisk*d,uint64_t generation,sector_t sector,struct mbuf*b);
extern void brelse(struct mbuf*b);
/* Charge before changing bytes; an admission error leaves the old data valid. */
extern int mark_buffer_dirty(struct mbuf*b,struct buffer_writeback*wb);
/* Submit one dirty block with holder; unlike Linux there is no journal. */
extern int sync_dirty_buffer(struct mbuf*b,void*holder);
/* Byte-range reads and writes through cached logical blocks. */
extern int mbuf_read(gendisk*d,uint64_t generation,uint64_t pos,void*data,size_t len,size_t*done);
extern int mbuf_write(gendisk*d,uint64_t generation,uint64_t pos,const void*data,size_t len,
	void*holder,struct buffer_writeback*wb,bool unprotected,size_t*done);
extern int buffer_parse_mount_options(const char*options,char*out,
	size_t capacity,unsigned*dirty_limit);
extern int buffer_writeback_init_limit(struct buffer_writeback*wb,gendisk*d,
	mutex*lock,void*holder,uint64_t generation,unsigned limit);
extern int buffer_writeback_init(struct buffer_writeback*wb,gendisk*d,mutex*lock,void*holder,uint64_t generation,const char*options);
extern int sync_mapping_buffers(struct buffer_writeback*wb);
/* Drop metadata dirtied before a mount was forced read-only by its driver. */
extern int buffer_discard_dirty(struct buffer_writeback*wb);
extern int buffer_invalidate_buffers(struct buffer_writeback*wb);
/* Drops the clean blocks of a disk nobody can read any more; EBUSY if some are still in use. */
extern int buffer_discard_disk(gendisk*d);
extern int buffer_shutdown_result(struct buffer_writeback*wb,int error,bool*finished);
extern void buffer_writeback_destroy(struct buffer_writeback*wb);
#endif
