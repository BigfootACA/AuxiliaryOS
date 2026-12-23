/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_FILE_STAMP_H
#define AUXILIARYOS_USER_FILE_STAMP_H

#include<stddef.h>
#include<stdio.h>
#include<sys/stat.h>

#define USER_FILE_STAMP_MAX 160

/* Names a file's present contents, to notice a change made by someone else. */
static inline int user_file_stamp(const char*path,char*stamp,size_t size){
	struct stat status;
	if(stat(path,&status)<0)return -1;
	snprintf(stamp,size,"%llx:%llx:%lld:%lld.%09lld:%lld.%09lld",
		(unsigned long long)status.st_dev,(unsigned long long)status.st_ino,
		(long long)status.st_size,
		(long long)status.st_mtim.tv_sec,(long long)status.st_mtim.tv_nsec,
		(long long)status.st_ctim.tv_sec,(long long)status.st_ctim.tv_nsec);
	return 0;
}

#endif
