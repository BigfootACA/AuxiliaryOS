/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Print memory management infos
 *
 */

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdbool.h>
#include<string.h>
#include<readable.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>

void mm_print_phy_map(void){
	char buff[32],buf[1024];
	memory_map item;
	size_t size,i,nl=1,bl=1,el=1,sl=1,x;
	log_debug("Physical memory map:");
	for(i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		nl=MAX(nl,strlen(item.name));
		bl=MAX(bl,hexlen(item.base));
		el=MAX(el,hexlen(item.base+item.size));
		sl=MAX(sl,hexlen(item.size));
	}
	for(i=0;mm_get_phy_map_item(&item,MEM_UNKNOWN,i);i++){
		memzero(buf,sizeof(buf));
		snlprintf(
			buf,sizeof(buf)-1,"  %6s %s",
			mm_phy_mem_type_to_str(item.type,"unk"),
			item.name
		);
		for(x=strlen(item.name);x<nl;x++)strlcat(buf," ",sizeof(buf)-1);
		strlcat(buf," 0x",sizeof(buf)-1);
		for(x=hexlen(item.base);x<bl;x++)strlcat(buf,"0",sizeof(buf)-1);
		snlprintf(buf,sizeof(buf)-1,"%"FMT_H64" - 0x",item.base);
		for(x=hexlen(item.base+item.size);x<el;x++)strlcat(buf,"0",sizeof(buf)-1);
		snlprintf(buf,sizeof(buf)-1,"%"FMT_H64" size 0x",item.base+item.size);
		for(x=hexlen(item.size);x<sl;x++)strlcat(buf,"0",sizeof(buf)-1);
		snlprintf(
			buf,sizeof(buf)-1,
			"%"FMT_H64" / %"FMT_U64" bytes / %s nomap=%u nc=%u wt=%u",
			item.size,item.size,readable_float(buff,item.size),
			item.flags.bits.nomap?1U:0U,
			item.flags.bits.uncached?1U:0U,
			item.flags.bits.write_through?1U:0U
		);
		log_print(LOG_DEBUG,buf);
	}
	size=mm_get_phy_type_size(MEM_AVAILABLE);
	size+=mm_get_phy_type_size(MEM_HEAP);
	log_info(
		"mm: total available memory size: 0x%"FMT_HS" / %"FMT_S" bytes / %s",
		size,size,readable_float(buff,size)
	);
}
