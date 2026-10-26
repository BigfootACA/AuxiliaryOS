/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Dynamic object program-header information. */
#ifndef _LINK_H
#define _LINK_H

#include<stddef.h>
#include<stdint.h>
#include<elf.h>

#ifdef __cplusplus
extern "C"{
#endif

#if __SIZEOF_POINTER__==8
typedef Elf64_Addr dlpi_addr_t;
typedef Elf64_Phdr dlpi_phdr_t;
typedef Elf64_Half dlpi_phnum_t;
#else
typedef Elf32_Addr dlpi_addr_t;
typedef Elf32_Phdr dlpi_phdr_t;
typedef Elf32_Half dlpi_phnum_t;
#endif

struct dl_phdr_info{
	dlpi_addr_t dlpi_addr;
	const char*dlpi_name;
	const dlpi_phdr_t*dlpi_phdr;
	dlpi_phnum_t dlpi_phnum;
	unsigned long long dlpi_adds;
	unsigned long long dlpi_subs;
	size_t dlpi_tls_modid;
	void*dlpi_tls_data;
};

extern int dl_iterate_phdr(
	int(*callback)(struct dl_phdr_info*,size_t,void*),void*data
);

#ifdef __cplusplus
}
#endif
#endif
