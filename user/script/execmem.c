/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"execmem.h"
#include<errno.h>
#include<sys/mman.h>
#include<sys/auxv.h>

static size_t exec_size(size_t size){
	unsigned long page=getauxval(AT_PAGESZ);
	if(page<=0||((size_t)page&((size_t)page-1))||!size||size>SIZE_MAX-((size_t)page-1)){
		errno=EINVAL;return 0;
	}
	return (size+(size_t)page-1)&~((size_t)page-1);
}

void*script_exec_alloc(size_t size){
	if(!(size=exec_size(size)))return NULL;
	void*p=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	return p==MAP_FAILED?NULL:p;
}

int script_exec_protect(void*address,size_t size,int protection){
	unsigned long page=getauxval(AT_PAGESZ);
	if(page<=0||!address||(uintptr_t)address%(size_t)page||!size||size%(size_t)page||
		(protection!=PROT_READ&&protection!=(PROT_READ|PROT_WRITE)&&
		protection!=(PROT_READ|PROT_EXEC))||size>UINTPTR_MAX-(uintptr_t)address){
		errno=EINVAL;return -1;
	}
	if(mprotect(address,size,protection)<0)return -1;
#ifdef SCRIPT_HOST_TEST
	if(protection&PROT_EXEC)__builtin___clear_cache(address,(char*)address+size);
#endif
	/* Gaining EXEC publishes the instruction cache in this kernel. */
	return 0;
}

void script_exec_free(void*address,size_t size){
	if(address&&(size=exec_size(size)))munmap(address,size);
}
