/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MODULE_PRIVATE_H
#define _MODULE_PRIVATE_H
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<elf.h>
#include<kernel/core/module.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/core/dyndbg.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<kernel/fs/filesystem.h>
#include"reloc.h"
#include<mmu.h>
#include<generated/module-vermagic.h>

#define MODULE_MAX_SIZE (16U*1024U*1024U)
#define MODULE_MAX_DEPS 64
#define MODULE_MAX_DEPTH 8
#define MODULE_MAX_DEP_NAME 64
#define MODULE_VERMAGIC_SIZE 128
enum module_state{MODULE_COMING,MODULE_LIVE,MODULE_GOING};
struct module{
	module*next;
	module*self;
	char name[64];
	char vermagic[MODULE_VERMAGIC_SIZE];
	char args[1024];
	unsigned references;
	unsigned depth;
	enum module_state state;
	bool gpl;
	void*image;
	size_t size;
	page**pages;
	bool*linear_ro;
	size_t npages;
	const module_symbol*exports;
	size_t nexports;
	module*dependencies[MODULE_MAX_DEPS];
	size_t ndependencies;
	int(*init)(void);
	int(*exit)(void);
	dyndbg_site *dyndbg_start;
	size_t dyndbg_count;
};
extern module*modules;
extern mutex module_lock;
extern spinlock module_state_lock;
extern int module_prepare(module*m,const void*image,size_t size,unsigned depth);
extern int module_memory_free(module*m);
extern int module_resolve(module*m,const char*name,bool weak,uint64_t*value);
extern int module_request_locked(const char*name,const char*args,unsigned depth);
extern int module_load_locked(const char*name,const void*image,size_t size,const char*args,unsigned depth);
extern bool module_name_valid(const char*name);
extern int module_pin_dependency(module*m,const char*name,unsigned depth);
#ifdef CONFIG_MODULE_SELFTEST
extern bool module_test_fail_memory_free;
extern bool vmalloc_test_fail_unmap;
extern int module_test_entry_check(const Elf64_Shdr*section,const Elf64_Sym*symbol);
#endif
#endif
