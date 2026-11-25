/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LIBS_BOOT_FDT_H
#define LIBS_BOOT_FDT_H

#include<stdint.h>
#include<stddef.h>

#define BOOT_FDT_MAX_SIZE (2U*1024U*1024U)
#define BOOT_FDT_INITRD_PLACEHOLDER UINT64_C(1)

typedef struct boot_fdt_range{
	uint64_t base;
	uint64_t size;
}boot_fdt_range;

/* Build an owned native Linux DTB. UINT64_MAX means the source physical
 * address is unknown. The source and unrelated firmware reservations remain
 * untouched; stale host initrd, EFI and entropy properties are not inherited. */
extern int boot_fdt_native_copy(
	const void*source,size_t source_size,uint64_t source_physical,
	uint64_t initrd,size_t initrd_size,const char*commandline,void**out,size_t*out_size
);
/* Relocate the initrd of a private copy once destination placement is known.
 * Its size must match the original copy; the packed blob size stays unchanged. */
extern int boot_fdt_native_initrd(void*tree,uint64_t address,size_t size);
/* Add static no-map reserved-memory nodes to an owned native DTB. */
extern int boot_fdt_native_reserve(void**tree,size_t*size,const boot_fdt_range*ranges,size_t count);

#ifdef USER
/* Read a DTB file into an owned buffer, rejecting anything that is not a
 * complete, well-formed tree whose declared size matches the file. */
extern int boot_fdt_load_file(const char*path,void**out,size_t*out_size);
#endif

#endif
