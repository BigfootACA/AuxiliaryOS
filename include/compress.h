/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _COMPRESS_H
#define _COMPRESS_H
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct compressor compressor;
typedef struct compressor_stream compressor_stream;

typedef enum compressor_operation{
	COMPRESSOR_OP_COMPRESS,
	COMPRESSOR_OP_DECOMPRESS,
}compressor_operation;

typedef enum compressor_step{
	COMPRESSOR_STEP_MORE,
	COMPRESSOR_STEP_INPUT,
	COMPRESSOR_STEP_OUTPUT,
	COMPRESSOR_STEP_DONE,
	COMPRESSOR_STEP_MEMBER,
}compressor_step;

typedef enum compressor_checksum{
	COMPRESSOR_CHECKSUM_DEFAULT,
	COMPRESSOR_CHECKSUM_NONE,
	COMPRESSOR_CHECKSUM_CRC32,
	COMPRESSOR_CHECKSUM_CRC64,
	COMPRESSOR_CHECKSUM_SHA256,
	COMPRESSOR_CHECKSUM_XXH32,
	COMPRESSOR_CHECKSUM_XXH64,
}compressor_checksum;

#define COMPRESSOR_LEVEL_DEFAULT (-1)
#define COMPRESSOR_F_ALLOW_TRAILING (1U<<0)
#define COMPRESSOR_F_NO_CONCAT (1U<<1)
#define COMPRESSOR_F_ACCELERATE (1U<<2)
/* Stop after the current member; the caller owns the following bytes. */
#define COMPRESSOR_F_SINGLE_MEMBER (1U<<3)

typedef enum compressor_capability{
	COMPRESSOR_CAP_COMPRESS   = 1U<<0,
	COMPRESSOR_CAP_DECOMPRESS = 1U<<1,
	COMPRESSOR_CAP_DICTIONARY = 1U<<2,
	COMPRESSOR_CAP_MULTI      = 1U<<3,
}compressor_capability;

typedef struct compressor_options{
	size_t size;
	int level;
	size_t window_limit;
	size_t memory_limit; /* context and payload; allocator headers excluded */
	size_t output_limit; /* streaming decode must set this */
	size_t member_limit; /* member headers accepted; zero selects default */
	size_t block_size;
	compressor_checksum checksum;
	uint32_t flags;
	const void*dictionary;
	size_t dictionary_size;
	size_t reserved[4];
}compressor_options;

typedef struct compressor_io{
	const void*input;
	size_t input_size;
	size_t input_used;
	void*output;
	size_t output_size;
	size_t output_used;
}compressor_io;

extern const char*compressor_name(const compressor*c);
extern const char*compressor_primary_ext(const compressor*c);
extern const char*compressor_primary_mime(const compressor*c);
extern const char*const*compressor_names(const compressor*c);
extern const char*const*compressor_exts(const compressor*c);
extern const char*const*compressor_mimes(const compressor*c);
extern unsigned compressor_capabilities(const compressor*c);
extern int compressor_level_min(const compressor*c);
extern int compressor_level_max(const compressor*c);

extern compressor*compressor_get_by_name(const char*name);
extern compressor*compressor_get_by_ext(const char*ext);
extern compressor*compressor_get_by_filename(const char*path);
extern compressor*compressor_get_by_mime(const char*mime);
extern compressor*compressor_get_by_format(const void*data,size_t len);
extern bool compressor_is_compressed(const void*data,size_t len);

extern int compressor_options_init(const compressor*c,compressor_options*opts);
extern int compressor_compress(compressor*c,const compressor_options*opts,compressor_io*io);
extern int compressor_decompress(compressor*c,const compressor_options*opts,compressor_io*io);

/* process() consumes and verifies trailers; finish() marks end of input.
 * MEMBER reports a valid next member when NO_CONCAT is set. */
extern int compressor_stream_open(compressor*c,compressor_operation op,
	const compressor_options*opts,compressor_stream**out);
extern int compressor_stream_prepare(compressor_stream*s,unsigned window);
extern size_t compressor_stream_memory(const compressor_stream*s);
extern size_t compressor_stream_allocations(const compressor_stream*s);
extern int compressor_stream_process(compressor_stream*s,compressor_io*io,
	compressor_step*step);
extern int compressor_stream_finish(compressor_stream*s,compressor_io*io,
	compressor_step*step);
/* Reuse a stream without releasing its codec workspace. */
extern int compressor_stream_reset(compressor_stream*s);
extern void compressor_stream_close(compressor_stream*s);

#ifdef __cplusplus
}
#endif
#endif
