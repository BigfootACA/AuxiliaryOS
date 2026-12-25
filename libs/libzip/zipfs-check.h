#ifndef LIBZIP_ZIPFS_CHECK_H
#define LIBZIP_ZIPFS_CHECK_H

#include<stddef.h>
#include<stdint.h>

typedef int(*zipfs_read_fn)(void*context,uint64_t offset,void*buffer,size_t length);

typedef struct zipfs_layout{
	uint64_t central_offset;
	uint64_t central_size;
	uint64_t entries;
	uint64_t archive_size;
	/* Filled by zipfs_extra_fields(), for both kinds of header. */
	uint64_t extra_fields;
	uint64_t extra_bytes;
}zipfs_layout;

typedef struct zipfs_extent{
	uint64_t start;
	uint64_t end;
}zipfs_extent;

extern int zipfs_preflight(zipfs_read_fn read,void*context,uint64_t size,zipfs_layout*layout);
extern int zipfs_extra_fields(zipfs_read_fn read,void*context,zipfs_layout*layout);
extern int zipfs_extents_check(zipfs_extent*extents,size_t count,uint64_t central_offset);

#endif
