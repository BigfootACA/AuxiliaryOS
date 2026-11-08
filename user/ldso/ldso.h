/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LDSO_H
#define LDSO_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<elf.h>
#include<elf-native.h>
#include<kernel/task/syscall.h>

#if defined(__x86_64__)
#undef SYS_close
#undef SYS_exit
#undef SYS_exit_group
#undef SYS_gettid
#undef SYS_lseek
#undef SYS_mmap
#undef SYS_munmap
#undef SYS_openat
#undef SYS_read
#undef SYS_sched_yield
#undef SYS_write
#define SYS_close      3
#define SYS_exit       60
#define SYS_exit_group 231
#define SYS_gettid     186
#define SYS_lseek      8
#define SYS_mmap       9
#define SYS_munmap     11
#define SYS_openat     257
#define SYS_read       0
#define SYS_sched_yield 24
#define SYS_write      1
#endif

#define LDSO_MAX_MODULES 32
#define LDSO_MAX_DEPS 16
#define LDSO_MAX_SEGMENTS 16
#define LDSO_PATH_MAX 256
#define LDSO_ERROR_MAX 512
#define LDSO_LIB_PREFIX "/lib/"

enum{
	LDSO_ERR_NONE,
	LDSO_ERR_OPEN,
	LDSO_ERR_FORMAT,
	LDSO_ERR_MEMORY,
	LDSO_ERR_TLS,
	LDSO_ERR_DEPENDENCY,
	LDSO_ERR_SYMBOL,
	LDSO_ERR_RELOC,
	LDSO_ERR_HANDLE,
	LDSO_ERR_FLAGS,
	LDSO_ERR_NOLOAD,
	LDSO_ERR_UNSUPPORTED,
};

#if __SIZEOF_POINTER__==8
typedef Elf64_Ehdr Elf_Ehdr;
typedef Elf64_Phdr Elf_Phdr;
typedef Elf64_Dyn Elf_Dyn;
typedef Elf64_Sym Elf_Sym;
typedef Elf64_Rela Elf_Rela;
typedef Elf64_Addr Elf_Addr;
typedef Elf64_Shdr Elf_Shdr;
#define ELF_R_TYPE ELF64_R_TYPE
#define ELF_R_SYM ELF64_R_SYM
#define ELF_ST_BIND ELF64_ST_BIND
#define ELF_ST_TYPE ELF64_ST_TYPE
#define ELF_ST_VISIBILITY ELF64_ST_VISIBILITY
#else
typedef Elf32_Ehdr Elf_Ehdr;
typedef Elf32_Phdr Elf_Phdr;
typedef Elf32_Dyn Elf_Dyn;
typedef Elf32_Sym Elf_Sym;
#if defined(__riscv)
typedef Elf32_Rela Elf_Rela;
#define LDSO_USE_RELA 1
#else
typedef Elf32_Rel Elf_Rela;
#endif
typedef Elf32_Addr Elf_Addr;
typedef Elf32_Shdr Elf_Shdr;
#define ELF_R_TYPE ELF32_R_TYPE
#define ELF_R_SYM ELF32_R_SYM
#define ELF_ST_BIND ELF32_ST_BIND
#define ELF_ST_TYPE ELF32_ST_TYPE
#define ELF_ST_VISIBILITY ELF32_ST_VISIBILITY
#endif

typedef struct{
	uintn_t vaddr;
	uintn_t memsz;
	uint64_t offset;
	uint64_t filesz;
	uint32_t flags;
}ldso_segment;

struct dl_phdr_info;

typedef struct ldso_module{
	char name_buf[LDSO_PATH_MAX];
	char soname_buf[LDSO_PATH_MAX];
	const char*name;
	const char*soname;
	uintn_t base;
	uintn_t dynamic;
	uintn_t dynamic_end;
	uintn_t phdr;
	size_t phnum;
	uintn_t map_base;
	size_t map_size;
	Elf_Sym*symtab;
	const char*strtab;
	size_t sym_count;
	uint32_t*hashtab;
	uint32_t*gnu_hashtab;
	size_t gnu_chain_count;
	const char*runpath;
	ldso_segment segments[LDSO_MAX_SEGMENTS];
	size_t segment_count;
	Elf_Rela*rela;
	size_t rela_count;
	Elf_Rela*jmprel;
	size_t jmprel_count;
	void(**init_array)(void);
	size_t init_array_count;
	void(*init)(void);
	void(**fini_array)(void);
	size_t fini_array_count;
	void(*fini)(void);
	struct ldso_module*deps[LDSO_MAX_DEPS];
	size_t dep_count;
	struct ldso_module*scope[LDSO_MAX_MODULES];
	size_t scope_count;
	unsigned long long order;
	unsigned refcount;
	unsigned flags;
	unsigned used:1;
	unsigned global:1;
	unsigned loading:1;
	unsigned constructed:1;
	unsigned destroyed:1;
	unsigned nodelete:1;
	unsigned executable:1;
	bool relocated;
}ldso_module;

typedef struct{
	struct ldso_module*from;
	struct ldso_module*to;
}ldso_ref;

typedef struct{
	ldso_module*new_mods[LDSO_MAX_MODULES];
	size_t new_count;
	ldso_ref*refs;
	size_t ref_capacity;
	size_t ref_count;
	ldso_module*scope[LDSO_MAX_MODULES];
	size_t scope_count;
}ldso_load_context;

typedef struct{
	const char*name;
	uintn_t address;
}ldso_export;

extern intn_t syscall(intn_t no,...);
extern intn_t ldso_syscall(intn_t no,intn_t a0,intn_t a1,intn_t a2,intn_t a3,intn_t a4,intn_t a5);
extern void ldso_exit(int code);
extern void ldso_write_err(const char*msg);
extern void*ldso_memcpy(void*dst,const void*src,size_t n);
extern void*ldso_memset(void*dst,int c,size_t n);
extern int ldso_strcmp(const char*a,const char*b);
extern int ldso_strncmp(const char*a,const char*b,size_t n);
extern size_t ldso_strlen(const char*s);
extern void ldso_strcpy(char*dst,const char*src);
extern void ldso_strlcpy(char*dst,const char*src,size_t size);
extern const char*ldso_strchr(const char*s,int c);
extern const char*ldso_strrchr(const char*s,int c);
extern int ldso_starts(const char*s,const char*prefix);

extern int ldso_check_eh(const Elf_Ehdr*eh);
extern int ldso_load_path(const char*path,ldso_module*mod);
extern int ldso_parse_dynamic(ldso_module*mod);
extern Elf_Addr ldso_find_sym(const char*name,ldso_module**owner);
extern int ldso_relocate(ldso_module*mod);
extern void ldso_run_init(ldso_module*mod);
extern void ldso_run_fini(ldso_module*mod);
extern int ldso_main(void*sp);
#if defined(__aarch64__)
extern void ldso_start(void);
#else
extern void ldso_start(void*sp);
#endif

extern void ldso_lock(void);
extern void ldso_unlock(void);
extern void ldso_rt_init(void*sp);
extern char ldso_program[LDSO_PATH_MAX];
extern void ldso_error_set(int error,const char*a,const char*b,const char*c);
extern void ldso_error_clear(void);
extern int ldso_error_copy(char*buf,size_t size);
extern ldso_module*ldso_module_alloc(void);
extern unsigned long long ldso_order_next(void);
extern ldso_module*ldso_global_next(unsigned long long*after);
extern void ldso_module_free(ldso_module*mod);
extern ldso_module*ldso_module_by_handle(void*handle);
extern ldso_module*ldso_module_loaded(const char*name,ldso_module*requester);
extern int ldso_expand_origin(
	char*out,size_t size,const char*path,const ldso_module*requester
);
extern int ldso_file_exists(const char*path);
extern int ldso_find_file(
	char*out,size_t size,const char*name,const ldso_module*requester
);
extern ldso_module*ldso_load_tree(
	const char*name,ldso_module*requester,ldso_load_context*context
);
extern int ldso_load_dependencies(
	ldso_module*mod,ldso_load_context*context
);
extern void ldso_load_context_init(ldso_load_context*context);
extern void ldso_load_rollback(ldso_load_context*context);
extern int ldso_build_scope(ldso_load_context*context);
extern int ldso_relocate_tree(ldso_load_context*context);
extern void ldso_init_tree(ldso_load_context*context);
extern void ldso_release_module(ldso_module*mod);
extern void ldso_promote_global(ldso_module*mod);
extern int ldso_lookup_global(
	const char*name,ldso_module**owner,Elf_Sym**symbol
);
extern int ldso_lookup_group(
	ldso_module*root,const char*name,ldso_module**owner,Elf_Sym**symbol
);
extern int ldso_lookup_module(
	ldso_module*mod,const char*name,Elf_Sym**symbol
);
extern int ldso_module_readable(
	const ldso_module*mod,uintn_t address,size_t size,uintn_t*end
);
extern int ldso_module_writable(
	const ldso_module*mod,uintn_t address,size_t size
);
extern int ldso_module_string(
	const ldso_module*mod,size_t offset,const char**string
);
extern int ldso_symbol_exported(const Elf_Sym*sym);
extern uintn_t ldso_find_export(const char*name);
extern void*__ldso_dlopen(
	const char*file,int mode,char*error,size_t error_size
);
extern int __ldso_dlsym(
	void*handle,const char*name,void**result,char*error,size_t error_size
);
extern int __ldso_dlclose(void*handle,char*error,size_t error_size);
extern int __ldso_dladdr(
	const void*address,void*info,char*error,size_t error_size
);
extern int __ldso_dl_iterate_phdr(
	int(*callback)(struct dl_phdr_info*,size_t,void*),
	void*data,char*error,size_t error_size
);

extern ldso_module ldso_mods[LDSO_MAX_MODULES];
extern size_t ldso_mod_count;

#endif
