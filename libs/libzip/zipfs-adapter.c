/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<compress.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/time/timer.h>
#include"zipint.h"
#include"zipfs-adapter.h"
#include"zipfs-time.h"
extern time_t timer_read_second(void) __attribute__((weak));

#define ZIPFS_ENTRY_LIMIT (32U*1024U*1024U)

typedef struct deflate_context{
	zip_error_t*error;
	bool compress;
	bool eof;
	bool decoded;
	compressor*codec;
	compressor_options options;
	unsigned char*input;
	size_t input_size,input_used;
	unsigned char*output;
	size_t output_size,output_used;
}deflate_context;

static zip_uint64_t deflate_maximum(zip_uint64_t size){
	zip_uint64_t extra=(size+16383U)/16384U*5U+6U;
	return size>ZIP_UINT64_MAX-extra?ZIP_UINT64_MAX:size+extra;
}

static void*deflate_allocate(zip_uint16_t method,zip_uint32_t flags,zip_error_t*error){
	deflate_context*context;
	(void)method;
	if(!(context=calloc(1,sizeof(*context))))return NULL;
	context->error=error;
	context->compress=flags==UINT32_MAX?false:true;
	return context;
}

static void*inflate_allocate(zip_uint16_t method,zip_uint32_t flags,zip_error_t*error){
	deflate_context*context;
	(void)flags;
	context=deflate_allocate(method,UINT32_MAX,error);
	if(context)context->compress=false;
	return context;
}

static void deflate_deallocate(void*data){
	deflate_context*context=data;
	free(context);
}

static zip_uint16_t deflate_flags(void*data){
	(void)data;
	return 0;
}

static bool deflate_start(void*data,zip_stat_t*stat,zip_file_attributes_t*attributes){
	deflate_context*context=data;
	(void)attributes;
	context->codec=compressor_get_by_name("deflate");
	if(!context->codec)context->codec=compressor_get_by_name("raw-deflate");
	if(!context->codec)return false;
	int result=compressor_options_init(context->codec,&context->options);
	if(result){
		zip_error_set(context->error,ZIP_ER_ZLIB,result);
		return false;
	}
	context->options.output_limit=ZIPFS_ENTRY_LIMIT;
	if(!context->compress){
		if(!stat||!(stat->valid&ZIP_STAT_SIZE)||stat->size>ZIPFS_ENTRY_LIMIT)return false;
		context->output_size=(size_t)stat->size;
		if(!(context->output=malloc(context->output_size+1))){
			zip_error_set(context->error,ZIP_ER_MEMORY,0);
			return false;
		}
	}
	return true;
}

static bool deflate_end(void*data){
	deflate_context*context=data;
	free(context->input);free(context->output);
	return true;
}

static bool deflate_input(void*data,zip_uint8_t*input,zip_uint64_t length){
	deflate_context*context=data;
	unsigned char*grown;
	if(length>ZIPFS_ENTRY_LIMIT-context->input_used){zip_error_set(context->error,ZIP_ER_MEMORY,0);return false;}
	grown=realloc(context->input,context->input_used+(size_t)length);
	if(!grown){zip_error_set(context->error,ZIP_ER_MEMORY,0);return false;}
	context->input=grown;memcpy(context->input+context->input_used,input,(size_t)length);
	context->input_used+=(size_t)length;
	return true;
}

static bool deflate_eof(void*data){
	deflate_context*context=data;
	context->eof=true;
	return !context->compress||context->input_used==0;
}

static zip_compression_status_t deflate_process(void*data,zip_uint8_t*output,zip_uint64_t*length){
	deflate_context*context=data;
	compressor_io io;
	size_t left,want;
	int result;
	if(context->compress)return ZIP_COMPRESSION_NEED_DATA;
	if(!context->eof){*length=0;return ZIP_COMPRESSION_NEED_DATA;}
	if(!context->decoded){
		io.input=context->input;io.input_size=context->input_used;io.input_used=0;
		io.output=context->output;io.output_size=context->output_size+1;io.output_used=0;
		result=compressor_decompress(context->codec,&context->options,&io);
		if(result){zip_error_set(context->error,ZIP_ER_ZLIB,result);return ZIP_COMPRESSION_ERROR;}
		if(io.output_used!=context->output_size){
			zip_error_set(context->error,ZIP_ER_ZLIB,EIO);
			return ZIP_COMPRESSION_ERROR;
		}
		context->decoded=true;
	}
	left=context->output_size-context->output_used;
	want=*length<left?(size_t)*length:left;
	if(want)memcpy(output,context->output+context->output_used,want);
	context->output_used+=want;
	*length=want;
	return context->output_used>=context->output_size?ZIP_COMPRESSION_END:ZIP_COMPRESSION_OK;
}

zip_compression_algorithm_t zip_algorithm_deflate_compress={
	deflate_maximum,deflate_allocate,deflate_deallocate,deflate_flags,20,
	deflate_start,deflate_end,deflate_input,deflate_eof,deflate_process
};
zip_compression_algorithm_t zip_algorithm_deflate_decompress={
	deflate_maximum,inflate_allocate,deflate_deallocate,deflate_flags,20,
	deflate_start,deflate_end,deflate_input,deflate_eof,deflate_process
};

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
	time_t value=timer_read_second?timer_read_second():0;
	if(result)*result=value;
	return value;
}

/* One allocation, with the heap's rounding and header. */
static zip_uint64_t heap_cost(zip_uint64_t size){
	return ((size+15U)&~(zip_uint64_t)15U)+32U;
}

static zip_uint64_t string_cost(const zip_string_t*string){
	if(!string)return 0;
	zip_uint64_t cost=heap_cost(sizeof(*string))+heap_cost(string->length+1U);
	if(string->converted)cost+=heap_cost(string->converted_length+1U);
	return cost;
}

zip_uint64_t zipfs_archive_footprint(zip_t*archive){
	zip_uint64_t cost;
	if(!archive)return 0;
	cost=heap_cost(sizeof(*archive))+string_cost(archive->comment_orig)+
		heap_cost(archive->nentry_alloc*sizeof(*archive->entry));
	for(zip_uint64_t i=0;i<archive->nentry;i++){
		const zip_dirent_t*entry=archive->entry[i].orig;
		if(!entry)continue;
		/* The entry, its node in the name table and that table's slot. */
		cost+=heap_cost(sizeof(*entry))+heap_cost(6U*sizeof(void*))+2U*sizeof(void*);
		cost+=string_cost(entry->filename)+string_cost(entry->comment);
		for(const zip_extra_field_t*field=entry->extra_fields;field;field=field->next)
			cost+=heap_cost(sizeof(*field))+(field->size?heap_cost(field->size):0);
	}
	return cost;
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
