/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<string.h>
#include"kifs-source.h"

#ifdef CONFIG_KIFS_COMPRESS_ZSTD
#include<compress.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include <kernel/mm/pinned.h>

extern const uint8_t kifs_zstd_data[];
extern const uint64_t kifs_zstd_size, kifs_payload_size;
#define KIFS_LOCATION(id) (&fs_kifs_##id##_offset)
#define KIFS_DECLARE(id) extern const uint64_t fs_kifs_##id##_offset
#else
#define KIFS_LOCATION(id) fs_kifs_##id##_data
#define KIFS_DECLARE(id) extern const char fs_kifs_##id##_data[]
#endif
#define KIFS_FILE(id,path,dir,file,mode) \
	KIFS_DECLARE(id); \
	extern const uint64_t fs_kifs_##id##_len;
#define KIFS_TEXT(id,path,text) \
	static const char fs_kifs_##id##_data[]=text; \
	static const uint64_t fs_kifs_##id##_len=sizeof(text)-1;
#define KIFS_MASKED_FILE(id,path,dir,file,mode) KIFS_FILE(id,path,dir,file,mode)
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective) \
	KIFS_FILE(id,path,dir,file,mode) \
	static const uint8_t fs_kifs_##id##_cap[] = { \
		(effective),0,0,2, \
		(permitted)&255,((permitted)>>8)&255,((permitted)>>16)&255,((permitted)>>24)&255, \
		(inheritable)&255,((inheritable)>>8)&255,((inheritable)>>16)&255,((inheritable)>>24)&255, \
		((uint64_t)(permitted)>>32)&255,((uint64_t)(permitted)>>40)&255, \
		((uint64_t)(permitted)>>48)&255,((uint64_t)(permitted)>>56)&255, \
		((uint64_t)(inheritable)>>32)&255,((uint64_t)(inheritable)>>40)&255, \
		((uint64_t)(inheritable)>>48)&255,((uint64_t)(inheritable)>>56)&255 \
	};
#define KIFS_DIR(path)
#define KIFS_LINK(path,target)
#include"contents.h"
#ifdef KIFS_TEST_CONTENTS
#include"contents-test.h"
#endif
#undef KIFS_FILE
#undef KIFS_MASKED_FILE
#undef KIFS_TEXT
#undef KIFS_DIR
#undef KIFS_LINK
#undef KIFS_CAP_FILE

#ifdef CONFIG_KIFS_BUILTIN
#define KIFS_FILE(id,path,dir,file,mode) \
	{path, FILE_NORMAL, KIFS_LOCATION(id), &fs_kifs_##id##_len, 0, mode, false, NULL, 0, 0, 0},
#define KIFS_MASKED_FILE(id,path,dir,file,mode) \
	{path, FILE_NORMAL, KIFS_LOCATION(id), &fs_kifs_##id##_len, 0, mode, true, NULL, 0, 0, 0},
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective) \
	{path, FILE_NORMAL, KIFS_LOCATION(id), &fs_kifs_##id##_len, 0, mode, false, \
	 fs_kifs_##id##_cap,sizeof(fs_kifs_##id##_cap),0,0},
#define KIFS_DIR(path) {path,FILE_FOLDER,NULL,NULL,0,0555,false,NULL,0,0,0},
#define KIFS_LINK(path,target) \
	{path,FILE_SYMLINK,target,NULL,sizeof(target)-1,0777,false,NULL,0,0,0},
#else
#define KIFS_FILE(id,path,dir,file,mode)
#define KIFS_MASKED_FILE(id,path,dir,file,mode)
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective)
#define KIFS_DIR(path)
#define KIFS_LINK(path,target)
#endif
#define KIFS_TEXT(id,path,text) \
	{path,FILE_NORMAL,fs_kifs_##id##_data,NULL,sizeof(text)-1,0444,false,NULL,0,0,0},
#ifdef CONFIG_KIFS_COMPRESS_ZSTD
static kifs_node builtin_nodes[] = {
#else
static const kifs_node builtin_nodes[] = {
#endif
#include"contents.h"
#ifdef KIFS_TEST_CONTENTS
#include"contents-test.h"
#endif
};
#undef KIFS_FILE
#undef KIFS_MASKED_FILE
#undef KIFS_TEXT
#undef KIFS_DIR
#undef KIFS_LINK
#undef KIFS_CAP_FILE

#ifdef CONFIG_KIFS_COMPRESS_ZSTD
int kifs_unpack_zstd(const void *input, size_t input_size, void *output,
		     size_t output_size)
{
	static const uint8_t magic[] = { 0x28, 0xb5, 0x2f, 0xfd };
	const uint8_t *frame = input;
	compressor *codec = compressor_get_by_name("zstd");
	compressor_options opts;
	compressor_io io = {
		.input = input, .input_size = input_size,
		.output = output, .output_size = output_size,
	};
	int r;

	/* Require a standard frame with Content_Checksum_Flag (RFC 8878). */
	if (!frame || input_size <= sizeof(magic) ||
	    memcmp(frame, magic, sizeof(magic)) || !(frame[sizeof(magic)] & BIT(2)))
		return EBADMSG;
	if (!codec)
		return ENOTSUP;
	r = compressor_options_init(codec, &opts);
	if (r)
		return r;
	opts.window_limit = 1U << 20;
	opts.output_limit = output_size;
	opts.member_limit = 1;
	r = compressor_decompress(codec, &opts, &io);
	if (r)
		return r;
	return io.input_used == input_size && io.output_used == output_size ?
		0 : EBADMSG;
}

static int builtin_unpack(void)
{
	static mm_pinned_region *backing;
	uint64_t start = system_sample_ns();
	uint8_t *data;
	int r;

	if (backing)
		return 0;
#if SIZE_MAX < UINT64_MAX
	if (kifs_payload_size > SIZE_MAX || kifs_zstd_size > SIZE_MAX)
		return EOVERFLOW;
#endif
	backing = mm_pinned_alloc_scattered(kifs_payload_size / PAGE_SIZE);
	if (!backing)
		return ENOMEM;
	data = mm_pinned_data(backing);
	r = kifs_unpack_zstd(kifs_zstd_data, kifs_zstd_size, data, kifs_payload_size);
	if (r) {
		mm_pinned_unref(backing);
		backing = NULL;
		return r;
	}
	/* Offsets and lengths come from the assembler that laid out the files. */
	for (size_t i = 0; i < ARRAYLEN(builtin_nodes); i++) {
		kifs_node *node = &builtin_nodes[i];

		if (node->len)
			node->data = data + *(const uint64_t *)node->data;
	}
	log_info("KIFS expanded %llu bytes to %llu in %llu us",
		 (unsigned long long)kifs_zstd_size, (unsigned long long)kifs_payload_size,
		 (unsigned long long)((system_sample_ns() - start) / 1000));
	return 0;
}
#endif

static const kifs_node*builtin_lookup(const char*path){
	for(size_t i=0;i<ARRAYLEN(builtin_nodes);i++)
		if(!strcmp(builtin_nodes[i].path,path))return &builtin_nodes[i];
	return NULL;
}

static const kifs_node*builtin_at(size_t index){
	return index<ARRAYLEN(builtin_nodes)?&builtin_nodes[index]:NULL;
}

static size_t builtin_count(void){
	return ARRAYLEN(builtin_nodes);
}

static size_t builtin_bytes(void){
	size_t bytes=0;
	for(size_t i=0;i<ARRAYLEN(builtin_nodes);i++)
		bytes+=kifs_node_size(&builtin_nodes[i]);
	return bytes;
}

const kifs_source kifs_source_builtin={
	.name="builtin",
#ifdef CONFIG_KIFS_COMPRESS_ZSTD
	.init = builtin_unpack,
#endif
	.lookup=builtin_lookup,.at=builtin_at,
	.count=builtin_count,.bytes=builtin_bytes,
};
