/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<string.h>
#include"kifs-source.h"

#define KIFS_FILE(id,path,dir,file,mode) \
	extern const char fs_kifs_##id##_data[]; \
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
	{path,FILE_NORMAL,fs_kifs_##id##_data,&fs_kifs_##id##_len,0,mode,false,NULL,0,0,0},
#define KIFS_MASKED_FILE(id,path,dir,file,mode) \
	{path,FILE_NORMAL,fs_kifs_##id##_data,&fs_kifs_##id##_len,0,mode,true,NULL,0,0,0},
#define KIFS_CAP_FILE(id,path,dir,file,mode,permitted,inheritable,effective) \
	{path,FILE_NORMAL,fs_kifs_##id##_data,&fs_kifs_##id##_len,0,mode,false, \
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
static const kifs_node builtin_nodes[]={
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
	.lookup=builtin_lookup,.at=builtin_at,
	.count=builtin_count,.bytes=builtin_bytes,
};
