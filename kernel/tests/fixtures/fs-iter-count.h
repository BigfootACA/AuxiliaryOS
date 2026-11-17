/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef FS_ITER_COUNT_H
#define FS_ITER_COUNT_H
#include<kernel/fs/filesystem.h>

typedef struct fs_iter_count{
	char*data;
	size_t size,capacity,short_limit;
	unsigned reads,writes;
	bool interrupt,stationary,zero_write;
}fs_iter_count;

extern file*fs_iter_count_file(fs_iter_count*state,bool native);
#endif
