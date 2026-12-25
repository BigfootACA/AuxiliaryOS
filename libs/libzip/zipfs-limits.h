#ifndef LIBZIP_ZIPFS_LIMITS_H
#define LIBZIP_ZIPFS_LIMITS_H

#define ZIPFS_MAX_ARCHIVE_SIZE       (16ULL<<30)
#define ZIPFS_MAX_CENTRAL_DIR_SIZE   (64ULL<<20)
#define ZIPFS_MAX_ENTRIES            262144U
#define ZIPFS_MAX_INDEX_SIZE         (64ULL<<20)
#define ZIPFS_MAX_ENTRY_SIZE         (8ULL<<30)
#define ZIPFS_MAX_TOTAL_SIZE         (64ULL<<30)
#define ZIPFS_EOCD_WINDOW            (128U<<10)
/* The library allocates for every extra field: in one header, room for 16 KiB of alignment padding. */
#define ZIPFS_MAX_HEADER_FIELDS      4096U
#define ZIPFS_MAX_EXTRA_FIELDS       (512U<<10)
/* Held only while the library parses: the tail it finds the end record in, the end comment and a local name. */
#define ZIPFS_TAIL_BUFFER            65578U
#define ZIPFS_MAX_STRING             65536U

#define ZIPFS_PACKAGE_ARCHIVE_SIZE   (32ULL<<20)
#define ZIPFS_PACKAGE_ENTRY_SIZE     (8ULL<<20)
#define ZIPFS_PACKAGE_TOTAL_SIZE     (64ULL<<20)
#define ZIPFS_PACKAGE_ENTRIES        4096U
#define ZIPFS_MAX_DEPTH              8U

#endif
