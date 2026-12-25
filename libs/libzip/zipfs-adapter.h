#ifndef LIBZIP_ZIPFS_ADAPTER_H
#define LIBZIP_ZIPFS_ADAPTER_H

#include"zip.h"

/* What the library's heap holds for an open archive; taken gives what one allocation takes from it. */
extern zip_uint64_t zipfs_archive_footprint(zip_t*archive,size_t(*taken)(size_t size));
extern int zipfs_entry_extent(
	zip_t*archive,zip_uint64_t index,zip_uint64_t*start,zip_uint64_t*end
);

#endif
