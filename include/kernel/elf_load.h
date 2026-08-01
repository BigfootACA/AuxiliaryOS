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

// a sane bound, an executable with more headers than this is not one
#define ELF_MAX_PHDRS 64

#if defined(HAVE_file)&&defined(HAVE_mm_struct)&&defined(HAVE_uintn_t)
/*
 * kernel/exec/elf/load.c: map every PT_LOAD segment of a native static ELF
 * executable into mm and report its entry point.
 */
extern int elf_load(file*f,mm_struct*mm,uintn_t*entry);

// kernel/exec/elf/load.c: the same, opening the path first
extern int elf_load_path(const char*path,mm_struct*mm,uintn_t*entry);

// kernel/exec/elf/load.c: place the initial user stack, reporting its top
extern int elf_setup_stack(mm_struct*mm,uintn_t*sp);

// build the standard argc/argv/envp initial stack for a static user image
extern int elf_setup_stack_args(
	mm_struct*mm,uintn_t*sp,char*const argv[],char*const envp[]
);
#endif

#ifdef __cplusplus
}
#endif
#endif
