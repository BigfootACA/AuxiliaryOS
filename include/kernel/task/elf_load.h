/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ELF program loading into a user address space
 *
 */

#ifndef _KERNEL_ELF_LOAD_H
#define _KERNEL_ELF_LOAD_H
#ifdef __cplusplus
extern "C"{
#endif

/* a sane bound, an executable with more headers than this is not one */
#define ELF_MAX_PHDRS 64

/*
 * What the strings of argv, or those of envp, may take with the pointers to
 * them: an eighth of the stack they are put on for each of the two.
 */
#define EXEC_ARG_BYTES_MAX 0x20000U

#if defined(HAVE_file)&&defined(HAVE_mm_struct)&&defined(HAVE_uintn_t)
/*
 * Aux vector values the dynamic linker and CRT expect on the initial stack.
 * at_base is 0 when the image has no PT_INTERP.
 */
typedef struct elf_aux_info{
	uintn_t at_phdr;
	uintn_t at_phent;
	uintn_t at_phnum;
	uintn_t at_entry;
	uintn_t at_base;
	uintn_t at_minsigstksz;
	const char*execfn;
	/*
	 * The ids it runs with, as AT_UID, AT_EUID, AT_GID and AT_EGID tell
	 * them, and AT_SECURE: whether it gained ids it was not run with, when
	 * a dynamic linker must not take LD_PRELOAD and the like from whoever
	 * ran it.
	 */
	uint32_t uid,euid,gid,egid;
	bool secure;
	bool trusted_interp;
}elf_aux_info;

/*
 * Map every PT_LOAD of a native ELF (static or with PT_INTERP) into mm using
 * file-backed MAP_PRIVATE demand paging. *entry is the address to jump to
 * (interpreter entry when PT_INTERP is present, otherwise the main entry).
 * aux receives AT_* fields for the initial stack (may be NULL).
 */
extern int elf_load(file*f,mm_struct*mm,uintn_t*entry,elf_aux_info*aux);

/* the same, opening the path first; path is used for AT_EXECFN */
extern int elf_load_path(const char*path,mm_struct*mm,uintn_t*entry,elf_aux_info*aux);

/* place the initial user stack, reporting its top */
extern int elf_setup_stack(mm_struct*mm,uintn_t*sp);

/*
 * Build argc/argv/envp[/auxv] on the initial stack. When aux is non-NULL,
 * append a Linux-style auxiliary vector after envp.
 */
extern int elf_setup_stack_args(
	mm_struct*mm,uintn_t*sp,char*const argv[],char*const envp[],
	const elf_aux_info*aux
);
#ifdef CONFIG_SELFTEST
/* Force AT_RANDOM generation to fail for the regression test. */
extern void elf_test_fail_random(bool fail);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
