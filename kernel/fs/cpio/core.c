/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ASCII cpio archive entry points.
 *
 * The archive variants register themselves, so this file only walks the
 * registry and drives the incremental parser; it knows no magic or header.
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
#include"cpio-private.h"

#define CPIO_VARIANT_LIMIT 8U

static const cpio_variant*variants[CPIO_VARIANT_LIMIT];
static size_t variant_count;
static bool variants_loaded;

static void variants_load(void){
	if(variants_loaded)return;
	variants_loaded=true;
	FOREACH_INITDATA(INITDATA_CPIO_VARIANT,item){
		const cpio_variant*variant=item.data->value;
		if(variant&&cpio_variant_register(variant)==EEXIST)continue;
	}
}

int cpio_variant_register(const cpio_variant*variant){
	if(!variant||!variant->name||!variant->format)return EINVAL;
	if(!variant->format->decode||!variant->format->trailer||
		!variant->format->header_size||
		variant->format->header_size>CPIO_HEADER_MAX||
		!variant->format->align)return EINVAL;
	for(size_t i=0;i<variant_count;i++)
		if(!strcmp(variants[i]->name,variant->name))return EEXIST;
	if(variant_count>=CPIO_VARIANT_LIMIT)return ENOMEM;
	variants[variant_count++]=variant;
	return 0;
}

const cpio_variant*cpio_variant_find(const void*image,size_t size){
	if(!image||size<CPIO_MAGIC_LEN)return NULL;
	variants_load();
	for(size_t i=0;i<variant_count;i++)
		if(!memcmp(image,variants[i]->magic,CPIO_MAGIC_LEN))
			return variants[i];
	return NULL;
}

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
	return cpio_variant_find(image,size)!=NULL;
}
