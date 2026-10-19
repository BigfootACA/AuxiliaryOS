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

#ifdef __cplusplus
extern "C"{
#endif

/* Largest object either interface creates. */
#define SHMEM_SIZE_MAX ((size_t)1U<<32)

/*
 * Create an anonymous file over a new object of size bytes. The name is
 * informational ("memfd:<name>" for memfd). flags are the file access flags
 * (FILE_READ, FILE_WRITE). The caller owns the returned reference.
 */
extern int shmem_file_create(const char*name,size_t size,file_flag flags,file**out);

/* True for a file returned by shmem_file_create(). */
extern bool shmem_file_is(const file*fo);

#ifdef __cplusplus
}
#endif

#endif
