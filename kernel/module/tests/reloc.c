/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<assert.h>
#include<errno.h>
#include<elf.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include"../reloc.h"

int main(void){
	uint64_t value=0;
	assert(!module_reloc_apply(EM_X86_64,R_X86_64_64,&value,UINT64_C(0xffff000000001000),7,0));
	assert(value==UINT64_C(0xffff000000001007));
	uint32_t word=0;
	assert(!module_reloc_apply(EM_X86_64,R_X86_64_PC32,&word,0x1000,-4,0x2000));
	assert(word==UINT32_C(0xffffeffc));
	assert(!module_reloc_apply(EM_X86_64,R_X86_64_32S,&word,UINT64_C(0xffffffff80000000),0,0));
	assert(word==UINT32_C(0x80000000));
	assert(module_reloc_apply(EM_X86_64,R_X86_64_32S,&word,UINT64_C(0x80000000),0,0)==ERANGE);
	assert(!module_reloc_apply(EM_X86_64,R_X86_64_PC32,&word,0x1000,0,UINT64_C(0xfffffffffffff000)));
	assert(word==0x2000);
	word=0xa5a5a5a5;
	assert(module_reloc_apply(EM_X86_64,R_X86_64_32,&word,UINT64_C(0x100000000),0,0)==ERANGE);
	assert(word==0xa5a5a5a5);
	assert(module_reloc_apply(EM_X86_64,R_X86_64_PC32,&word,UINT64_C(0x80000000),0,0)==ERANGE);
	word=0x94000000;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_CALL26,&word,0x1100,0,0x1000));
	assert(word==0x94000040);
	assert(module_reloc_apply(EM_AARCH64,R_AARCH64_CALL26,&word,0x08001000,0,0x1000)==ERANGE);
	assert(word==0x94000040);
	word=0x90000000;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_ADR_PREL_PG_HI21,&word,0x412345,0,0x400000));
	assert(word==0xd0000080);
	word=0x90000000;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_ADR_PREL_PG_HI21,&word,0,0,UINT64_C(0xfffffffffffff000)));
	assert(word==0xb0000000);
	word=0x91000000;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_ADD_ABS_LO12_NC,&word,0x123,0,0));
	assert(word==0x91048c00);
	word=0xf9400000;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_LDST64_ABS_LO12_NC,&word,0x128,0,0));
	assert(word==0xf9409400);
	assert(module_reloc_apply(EM_AARCH64,R_AARCH64_LDST64_ABS_LO12_NC,&word,0x123,0,0)==ERANGE);
	uint16_t half=0;
	assert(!module_reloc_apply(EM_AARCH64,R_AARCH64_PREL16,&half,0x1000,0,0x1100));
	assert(half==0xff00);
	assert(module_reloc_apply(EM_AARCH64,R_AARCH64_ABS16,&half,0,-1,0)==ERANGE);
	assert(half==0xff00);
	word=0xa5a5a5a5;
	assert(module_reloc_apply(EM_AARCH64,R_AARCH64_ABS32,&word,0,-1,0)==ERANGE);
	assert(word==0xa5a5a5a5);
	assert(module_reloc_size(EM_AARCH64,0xffff)==SIZE_MAX);
	assert(module_reloc_apply(EM_AARCH64,0xffff,&word,0,0,0)==ENOTSUP);
	puts("module relocations: arm64 and x86_64 values, bounds and rejected writes passed");
	return 0;
}
