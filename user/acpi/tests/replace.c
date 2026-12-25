/* SPDX-License-Identifier: LGPL-3.0-or-later */

/* user_replace_contents() over an fsync() that fails when it is told to. */
#include<errno.h>
#include<stdbool.h>
#include<string.h>
#include<unistd.h>

static unsigned fsync_calls,fsync_fails;

static int replace_fsync(int fd){
	if(++fsync_calls==fsync_fails){
		errno=EIO;
		return -1;
	}
	return fsync(fd);
}

#define fsync replace_fsync
#define user_atomic_write_stream replace_write_stream
#define user_atomic_write replace_write
#define user_replace_contents replace_contents
#include"../../atomic-write.c"

extern bool acpi_replace_fault_test(int fd,const void*old,const void*data,size_t size,unsigned call);

/* Whether the file has its old bytes, twice size of them, after that fsync() failed. */
bool acpi_replace_fault_test(int fd,const void*old,const void*data,size_t size,unsigned call){
	uint8_t left[256];
	bool failed;
	if(size*2U>=sizeof(left)||ftruncate(fd,0)<0||pwrite(fd,old,size*2U,0)!=(ssize_t)(size*2U))return false;
	fsync_calls=0,fsync_fails=call;
	failed=user_replace_contents(fd,data,size)<0&&errno==EIO;
	return failed&&pread(fd,left,sizeof(left),0)==(ssize_t)(size*2U)&&!memcmp(left,old,size*2U);
}
