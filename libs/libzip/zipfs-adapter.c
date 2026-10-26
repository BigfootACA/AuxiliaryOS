/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<kernel/time/timer.h>
#include"zipint.h"
#include"zipfs-adapter.h"
#include"zipfs-time.h"

/* STORE-only phase: DEFLATE waits for the shared compression framework. */
static void*deflate_allocate(zip_uint16_t method,zip_uint32_t flags,zip_error_t*error){
	(void)method,(void)flags;
	zip_error_set(error,ZIP_ER_OPNOTSUPP,0);
	return NULL;
}

static void deflate_deallocate(void*context){
	(void)context;
}

static zip_uint64_t deflate_maximum(zip_uint64_t size){
	return size;
}

static zip_uint16_t deflate_flags(void*context){
	(void)context;
	return 0;
}

static bool deflate_start(void*context,zip_stat_t*stat,zip_file_attributes_t*attributes){
	(void)context,(void)stat,(void)attributes;
	return false;
}

static bool deflate_end(void*context){
	(void)context;
	return false;
}

static bool deflate_input(void*context,zip_uint8_t*data,zip_uint64_t length){
	(void)context,(void)data,(void)length;
	return false;
}

static bool deflate_eof(void*context){
	(void)context;
	return false;
}

static zip_compression_status_t deflate_process(void*context,zip_uint8_t*data,zip_uint64_t*length){
	(void)context,(void)data,(void)length;
	return ZIP_COMPRESSION_ERROR;
}

#define DEFLATE_ALGORITHM \
	deflate_maximum,deflate_allocate,deflate_deallocate,deflate_flags,20, \
	deflate_start,deflate_end,deflate_input,deflate_eof,deflate_process

zip_compression_algorithm_t zip_algorithm_deflate_compress={DEFLATE_ALGORITHM};
zip_compression_algorithm_t zip_algorithm_deflate_decompress={DEFLATE_ALGORITHM};

/* zip_open_from_source shares an object with the stdio convenience entry point. */
zip_source_t*zip_source_file_create(const char*name,zip_uint64_t start,zip_int64_t length,zip_error_t*error){
	(void)name,(void)start,(void)length;
	zip_error_set(error,ZIP_ER_OPNOTSUPP,0);
	return NULL;
}

zip_source_t*zip_source_filep_create(FILE*file,zip_uint64_t start,zip_int64_t length,zip_error_t*error){
	(void)file,(void)start,(void)length;
	zip_error_set(error,ZIP_ER_OPNOTSUPP,0);
	return NULL;
}

zip_t*zip_fdopen(int descriptor,int flags,int*error){
	(void)descriptor,(void)flags;
	if(error)*error=ZIP_ER_OPNOTSUPP;
	return NULL;
}

zip_source_t*zip_source_pkware_encode(
	zip_t*archive,zip_source_t*source,zip_uint16_t method,int flags,const char*password
){
	(void)source,(void)method,(void)flags,(void)password;
	zip_error_set(&archive->error,ZIP_ER_OPNOTSUPP,0);
	return NULL;
}

time_t zipfs_time(time_t*result){
	time_t value=timer_read_second();
	if(result)*result=value;
	return value;
}

int zipfs_entry_extent(zip_t*archive,zip_uint64_t index,zip_uint64_t*start,zip_uint64_t*end){
	zip_uint64_t offset,finish;
	if(!archive||!start||!end)return EINVAL;
	if(index>=archive->nentry)return EINVAL;
	offset=_zip_file_get_offset(archive,index,&archive->error);
	if(!offset)return EIO;
	finish=_zip_file_get_end(archive,index,&archive->error);
	if(!finish||finish<offset||finish>(zip_uint64_t)ZIP_INT64_MAX)return EIO;
	*start=offset,*end=finish;
	return 0;
}
