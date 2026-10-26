#ifndef LIBZIP_ZIPFS_ADAPTER_H
#define LIBZIP_ZIPFS_ADAPTER_H

#include"zip.h"

extern int zipfs_entry_extent(
	zip_t*archive,zip_uint64_t index,zip_uint64_t*start,zip_uint64_t*end
);

#endif
