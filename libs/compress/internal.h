/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LIBS_COMPRESS_INTERNAL_H
#define _LIBS_COMPRESS_INTERNAL_H
#include<compress.h>

#define COMPRESSOR_CODEC_ABI 1U
#define COMPRESSOR_CODECS_MAX 8

typedef enum compressor_format{
	COMPRESSOR_FORMAT_GZIP,
	COMPRESSOR_FORMAT_ZLIB,
	COMPRESSOR_FORMAT_DEFLATE,
}compressor_format;

typedef struct compressor_codec_ops{
	int(*open)(void**context,compressor_operation op,int window_bits,int level,
		const void*dictionary,size_t dictionary_size);
	int(*process)(void*context,compressor_io*io,compressor_step*step,bool*end);
	int(*finish)(void*context,compressor_io*io,compressor_step*step,bool*end);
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

struct compressor{
	const char*name;
	const char*const*names;
	const char*const*exts;
	const char*const*mimes;
	const char*codec;
	compressor_format format;
	unsigned capabilities;
	int level_min;
	int level_max;
};

extern int compressor_codec_register(const compressor_codec*codec);
extern const compressor_codec*compressor_codec_select(const char*name,
	compressor_operation op,unsigned capabilities);
extern int compressor_zlib_register(void);

#endif
