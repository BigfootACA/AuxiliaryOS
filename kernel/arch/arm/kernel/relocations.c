/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process kernel relocations
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<elf.h>

void do_reloc_rel(void*image,void*start,void*end){
	uint32_t val=0;
	for(Elf32_Rel*r=start;r<(Elf32_Rel*)end;r++){
		void*dest=(void*)image+r->r_offset;
		memcpy(&val,dest,sizeof(val));
		switch(ELF32_R_TYPE(r->r_info)){
			case R_ARM_RELATIVE:
				val+=(uint32_t)image;
			break;
			default:continue;
		}
		memcpy(dest,&val,sizeof(val));
	}
}
