#ifndef _KERNEL_EXEC_ELF_LOADER_H
#define _KERNEL_EXEC_ELF_LOADER_H

#define TAG "elf"
#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<errno.h>
#include<string.h>
#include<list.h>
#include<elf.h>
#include<kernel/core/kernel.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/exec.h>

struct elf_loader{
	uint8_t elf_cls;
	union{
		struct{
			Elf32_Ehdr ehdr;
		}e32;
		struct{
			Elf64_Ehdr ehdr;
		}e64;
	};
};

#define xfield(el,type,field,value) ({\
	value _value;\
	switch((el)->elf_cls){\
		case ELFCLASS32:_value=((el)->e32.type.field);break;\
		case ELFCLASS64:_value=((el)->e64.type.field);break;\
		default:abort();\
	}\
	_value;\
})

extern int elf_loader_probe(file*f);
extern int elf_loader_init(exec_loader*ld);
extern int elf_loader_fini(exec_loader*ld);
extern int elf_loader_load_head(exec_loader*ld);
extern int elf_loader_prepare(exec_loader*ld,const exec_request*request,exec_image*image);

#endif
