/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Shared memory objects. A shmem object is a sparse array of pages that
 * belongs to no filesystem; it is reached only through the anonymous files
 * that memfd_create() returns and that System V segments keep internally.
 * Every page holds one reference for the object and one for each user
 * mapping, so a mapping keeps its pages after the object is gone.
 */

#ifndef KERNEL_MM_SHMEM_H
#define KERNEL_MM_SHMEM_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/fs/filesystem.h>

struct mempolicy;
struct page;

#ifdef __cplusplus
extern "C"{
#endif

/* Largest object either interface creates. */
#define SHMEM_SIZE_MAX ((uint64_t)1U<<32)

/*
 * Create an anonymous file over a new object of size bytes. The name is
 * informational ("memfd:<name>" for memfd). flags are the file access flags
 * (FILE_READ, FILE_WRITE). The caller owns the returned reference.
 */
extern int shmem_file_create(const char*name,size_t size,file_flag flags,file**out);
/* Fixed-size DMA backing; every shared CPU alias has the same cache type. */
extern int shmem_file_create_uncached(const char*name,size_t size,file_flag flags,file**out);

/* True for a file returned by shmem_file_create(). */
extern bool shmem_file_is(const file*fo);
extern int shmem_file_set_mempolicy(file*fo,struct mempolicy*policy);
extern struct mempolicy*shmem_file_get_mempolicy(file*fo);
extern int shmem_file_page_count(file*fo,struct page*p);
extern int shmem_file_exchange_page(file*fo,struct page*old,struct page*new);
extern bool shmem_file_uncached(file*fo);

/*
 * Seals, as Linux numbers them: once set they stay. SEAL keeps any more
 * from being added, SHRINK and GROW keep the size from going down or up.
 * WRITE and FUTURE_WRITE are not kept, and adding them is EINVAL. A new
 * object is sealed with SEAL, memfd_create with MFD_ALLOW_SEALING takes
 * it away.
 */
#define SHMEM_SEAL_SEAL         0x0001U
#define SHMEM_SEAL_SHRINK       0x0002U
#define SHMEM_SEAL_GROW         0x0004U
#define SHMEM_SEAL_WRITE        0x0008U
#define SHMEM_SEAL_FUTURE_WRITE 0x0010U

/* The seals of a shmem file, 0 with *seals set, or EINVAL for any other file. */
extern int shmem_get_seals(file*fo,unsigned*seals);

/*
 * Add seals: EPERM once SEAL is set, or the descriptor was not opened to
 * write; EINVAL for unknown ones, WRITE among them, or another file.
 */
extern int shmem_add_seals(file*fo,unsigned seals);

/* A new object open to seals, for memfd_create with MFD_ALLOW_SEALING. */
extern void shmem_allow_sealing(file*fo);

/*
 * [offset, offset+size) of the object, contiguous in kernel memory for as
 * long as kernel code needs it, as a compositor reads a client's buffer:
 * *addr points at offset. Pages not there yet are made, as a write would
 * make them, and each is held until shmem_kunmap, so the mapping stays
 * memory even should the object shrink; one sealed against shrinking keeps
 * showing what its users write. writable false maps it read only.
 */
typedef struct shmem_kmapping shmem_kmapping;
extern int shmem_kmap(file*fo,uint64_t offset,size_t size,bool writable,shmem_kmapping**out,void**addr);
extern void shmem_kunmap(shmem_kmapping*m);

#ifdef __cplusplus
}
#endif

#endif
