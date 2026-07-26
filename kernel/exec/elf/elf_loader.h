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
#include<kernel/kernel.h>
#include<kernel/filesystem.h>
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/exec.h>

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