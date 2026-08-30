/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LDSO_H
#define LDSO_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<elf.h>
#include<kernel/task/syscall.h>

#define LDSO_MAX_MODULES 32
#define LDSO_PATH_MAX 256
#define LDSO_LIB_PREFIX "/lib/"

#if __SIZEOF_POINTER__==8
typedef Elf64_Ehdr Elf_Ehdr;
typedef Elf64_Phdr Elf_Phdr;
typedef Elf64_Dyn Elf_Dyn;
typedef Elf64_Sym Elf_Sym;
typedef Elf64_Rela Elf_Rela;
typedef Elf64_Addr Elf_Addr;
#define ELF_R_TYPE ELF64_R_TYPE
#define ELF_R_SYM ELF64_R_SYM
#define ELF_ST_BIND ELF64_ST_BIND
#define ELF_ST_TYPE ELF64_ST_TYPE
#define LDSO_R_RELATIVE R_AARCH64_RELATIVE
#define LDSO_R_GLOB_DAT R_AARCH64_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_AARCH64_JUMP_SLOT
#define LDSO_R_ABS R_AARCH64_ABS64
#else
typedef Elf32_Ehdr Elf_Ehdr;
typedef Elf32_Phdr Elf_Phdr;
typedef Elf32_Dyn Elf_Dyn;
typedef Elf32_Sym Elf_Sym;
typedef Elf32_Rel Elf_Rela;
typedef Elf32_Addr Elf_Addr;
#define ELF_R_TYPE ELF32_R_TYPE
#define ELF_R_SYM ELF32_R_SYM
#define ELF_ST_BIND ELF32_ST_BIND
#define ELF_ST_TYPE ELF32_ST_TYPE
#define LDSO_R_RELATIVE R_ARM_RELATIVE
#define LDSO_R_GLOB_DAT R_ARM_GLOB_DAT
#define LDSO_R_JUMP_SLOT R_ARM_JUMP_SLOT
#define LDSO_R_ABS R_ARM_ABS32
#endif

typedef struct ldso_module{
	const char*name;
	uintn_t base;
	uintn_t dynamic;
	Elf_Sym*symtab;
	const char*strtab;
	uint32_t*hashtab;
	Elf_Rela*rela;
	size_t rela_count;
	Elf_Rela*jmprel;
	size_t jmprel_count;
	void(**init_array)(void);
	size_t init_array_count;
	void(*init)(void);
	bool relocated;
}ldso_module;

extern intn_t syscall(intn_t no,...);
extern intn_t ldso_syscall(intn_t no,intn_t a0,intn_t a1,intn_t a2,intn_t a3,intn_t a4,intn_t a5);
extern void ldso_exit(int code);
extern void ldso_write_err(const char*msg);
extern void*ldso_memcpy(void*dst,const void*src,size_t n);
extern void*ldso_memset(void*dst,int c,size_t n);
extern int ldso_strcmp(const char*a,const char*b);
extern size_t ldso_strlen(const char*s);
extern void ldso_strcpy(char*dst,const char*src);

extern int ldso_check_eh(const Elf_Ehdr*eh);
extern int ldso_load_path(const char*path,ldso_module*mod);
extern int ldso_parse_dynamic(ldso_module*mod);
extern Elf_Addr ldso_find_sym(const char*name,ldso_module**owner);
extern int ldso_relocate(ldso_module*mod);
extern void ldso_run_init(ldso_module*mod);
extern int ldso_main(void*sp);
extern void ldso_start(void*sp);

extern ldso_module ldso_mods[LDSO_MAX_MODULES];
extern size_t ldso_mod_count;

#endif
