/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_LIB_COMPRESS_INTERNAL_H
#define _KERNEL_LIB_COMPRESS_INTERNAL_H

#include<compress.h>

#define COMPRESSOR_CODEC_ABI 1U
#define COMPRESSOR_FORMATS_MAX 16
#define COMPRESSOR_PROBE_WINDOW 64U

typedef enum compressor_check{
	COMPRESSOR_CHECK_NONE,
	COMPRESSOR_CHECK_CRC32,
	COMPRESSOR_CHECK_ADLER32,
}compressor_check;

typedef struct compressor_codec_ops{
	int(*open)(void**context,compressor_operation op,int window_bits,int level,
		size_t window_limit,size_t memory_limit,
		const void*dictionary,size_t dictionary_size);
	int(*process)(void*context,compressor_io*io,compressor_step*step,bool*end);
	int(*finish)(void*context,compressor_io*io,compressor_step*step,bool*end);
	int(*reset)(void*context);
	size_t(*allocations)(const void*context);
	void(*close)(void*context);
}compressor_codec_ops;

typedef struct compressor_codec{
	uint32_t abi;
	const char*name;
	unsigned priority;
	unsigned capabilities;
	size_t(*memory)(compressor_operation op);
	const compressor_codec_ops*ops;
}compressor_codec;

struct compressor_stream;

/*
 * A format owns its framing: magic, member headers, trailers and the
 * boundary between two members. The core never looks at format bytes.
 */
typedef struct compressor_format_ops{
	int(*probe)(const void*data,size_t len);
	int(*open)(struct compressor_stream*stream);
	void(*close)(struct compressor_stream*stream);
	void(*reset)(struct compressor_stream*stream);
	int(*encode_header)(struct compressor_stream*stream);
	int(*decode_header)(struct compressor_stream*stream,compressor_io*io,
		compressor_step*step);
	int(*encode_trailer)(struct compressor_stream*stream);
	int(*decode_trailer)(struct compressor_stream*stream,compressor_io*io,
		compressor_step*step);
	int(*boundary)(struct compressor_stream*stream,compressor_io*io,
		compressor_step*step);
	int(*finish_boundary)(struct compressor_stream*stream,compressor_io*io);
	int(*validate_options)(const struct compressor*desc,
		const compressor_options*opts);
}compressor_format_ops;

struct compressor{
	const char*name;
	const char*const*names;
	const char*const*exts;
	const char*const*mimes;
	const compressor_codec*codec;
	const compressor_format_ops*ops;
	unsigned capabilities;
	compressor_check check;
	size_t trailer_size;
	size_t min_window;
	bool checks_input;
	bool implicit_end;
	int level_min;
	int level_max;
};

enum compressor_stream_state{
	COMPRESSOR_STREAM_HEADER,
	COMPRESSOR_STREAM_DATA,
	COMPRESSOR_STREAM_FLUSH,
	COMPRESSOR_STREAM_TRAILER,
	COMPRESSOR_STREAM_BOUNDARY,
	COMPRESSOR_STREAM_DONE,
	COMPRESSOR_STREAM_ERROR,
};

typedef struct compressor_stream{
	compressor*desc;
	const compressor_codec*codec;
	compressor_options opts;
	compressor_operation op;
	void*codec_ctx;
	void*format_ctx;
	enum compressor_stream_state state;
	int error;
	uint64_t total_in,total_out,member_out;
	uint32_t member_count;
	uint32_t check;
	bool use_dictionary;
	bool codec_end;
	uint8_t stage[32];
	size_t stage_len,stage_used;
	uint8_t trailer[16];
	size_t trailer_len,trailer_used;
	uint8_t probe[COMPRESSOR_PROBE_WINDOW];
	size_t boundary_pad;
}compressor_stream;

static inline bool compressor_memory_fits(size_t used,size_t limit,size_t size){
	return used<=limit&&size<=limit-used;
}

static inline bool compressor_mul_overflow(size_t items,size_t size,size_t*bytes){
	if(items&&size>SIZE_MAX/items)return true;
	*bytes=items*size;
	return false;
}

static inline uint32_t compressor_get_le32(const uint8_t*b){
	return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;
}

static inline uint32_t compressor_get_be32(const uint8_t*b){
	return (uint32_t)b[0]<<24|(uint32_t)b[1]<<16|(uint32_t)b[2]<<8|b[3];
}

static inline void compressor_put_le32(uint8_t*b,uint32_t v){
	b[0]=v;b[1]=v>>8;b[2]=v>>16;b[3]=v>>24;
}

static inline void compressor_put_be32(uint8_t*b,uint32_t v){
	b[0]=v>>24;b[1]=v>>16;b[2]=v>>8;b[3]=v;
}

extern uint32_t compressor_adler32(uint32_t adler,const void*data,size_t len);
extern int compressor_register_format(compressor*desc);
extern void compressor_test_reset(void);
extern int compressor_member_begin(compressor_stream*stream);
extern int compressor_member_reset(compressor_stream*stream);
extern int compressor_codec_open(compressor_stream*stream,unsigned window);
extern bool compressor_take_input(compressor_stream*stream,compressor_io*io,
	uint8_t*byte);
extern bool compressor_put_output(compressor_stream*stream,compressor_io*io,
	uint8_t byte);
extern int compressor_finish_output(compressor_stream*stream,compressor_step*step);

extern const compressor_codec compressor_zlib_codec;
extern const compressor_codec compressor_xz_codec;
extern const compressor_codec compressor_lzma_codec;
extern const compressor_codec compressor_bzip2_codec;
extern const compressor_codec compressor_lz4_frame_codec;
extern const compressor_codec compressor_lz4_legacy_codec;
extern const compressor_codec compressor_zstd_codec;

/* Thin access to the upstream LZ4 block codec for legacy framing. */
extern int compressor_lz4_block_decompress(const void*src,size_t src_size,
	void*dst,size_t dst_size,size_t*produced);
extern size_t compressor_lz4_compress_bound(size_t size);

#ifdef KERNEL
#include<kernel/core/initdata.h>
#define REGISTER_COMPRESSOR(_desc) \
	INITDATA(compressor_##_desc,INITDATA_COMPRESSOR,&(_desc))
#else
#define REGISTER_COMPRESSOR(_desc) \
	static void _compress_register_##_desc(void) cdecl_attr_constructor; \
	static void _compress_register_##_desc(void){ \
		(void)compressor_register_format(&(_desc)); \
	}
#endif

#endif
