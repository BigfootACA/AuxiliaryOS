/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ASCII cpio (newc) archive entry points
 *
 * The newc format is what Linux uses for its initramfs, produced by
 * `cpio --format=newc` or by gen_init_cpio. The incremental parser lives in
 * parser.c so compressed initramfs segments can be unpacked as they are
 * decompressed.
 *
 */

#define TAG "cpio"
#include<errno.h>
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/cpio.h>

#define CPIO_MAGIC_NEWC "070701"
#define CPIO_MAGIC_CRC  "070702"

int cpio_extract(file*root,const void*image,size_t size,size_t*count){
	cpio_parser*parser;
	size_t used=0,entries=0;
	int r;
	if(count)*count=0;
	if(unlikely(!root||!image||size==0))RET(EINVAL);
	if(unlikely(!(parser=cpio_parser_create(root))))RET(ENOMEM);
	r=cpio_parser_begin(parser,false);
	if(!r)r=cpio_parser_feed(parser,image,size,&used);
	if(!r)r=cpio_parser_end(parser,&entries);
	cpio_parser_destroy(parser);
	if(unlikely(r!=0))RET(r);
	if(count)*count=entries;
	log_verb("extracted %"FMT_S" entries",entries);
	return 0;
}

bool cpio_is_valid(const void*image,size_t size){
	const char*magic=image;
	if(unlikely(!image||size<6))return false;
	return
		memcmp(magic,CPIO_MAGIC_NEWC,6)==0||
		memcmp(magic,CPIO_MAGIC_CRC,6)==0;
}
