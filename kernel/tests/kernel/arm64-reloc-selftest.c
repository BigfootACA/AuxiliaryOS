// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "arm64-reloc-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<elf.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

extern bool arm64_reloc_rela_apply(const Elf64_Rela*r,void*image);
extern void do_reloc_rela(void*old,void*image,void*start,void*end);

#define FILL 0xa5a5a5a5a5a5a5a5ULL

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}

static Elf64_Rela rela(unsigned slot,unsigned symbol,unsigned type,int64_t addend){
	return (Elf64_Rela){
		.r_offset=VIRT_KERNEL_START+slot*sizeof(uint64_t),
		.r_info=ELF64_R_INFO(symbol,type),
		.r_addend=addend,
	};
}

static void image_fill(uint64_t*image){
	for(unsigned i=0;i<8;i++)image[i]=FILL;
}

static int arm64_reloc_selftest(void){
	uint64_t image[8];
	Elf64_Rela r,table[3];
	passed=failed=0;
	image_fill(image);
	r=rela(1,0,R_AARCH64_RELATIVE,(int64_t)VIRT_KERNEL_START+0x1230);
	check(arm64_reloc_rela_apply(&r,image)&&image[1]==(uint64_t)image+0x1230,
		"RELATIVE rebases a link-time address onto the load address");
	check(image[0]==FILL&&image[2]==FILL,"a relocation touches only its own slot");
	r=rela(2,3,R_AARCH64_GLOB_DAT,0);
	check(arm64_reloc_rela_apply(&r,image)&&image[2]==0,
		"GLOB_DAT against an undefined symbol resolves to zero");
	r=rela(3,5,R_AARCH64_ABS64,0x40);
	check(arm64_reloc_rela_apply(&r,image)&&image[3]==0x40,
		"ABS64 against an undefined symbol resolves to its addend");
	r=rela(4,0,0x2ff,0);
	check(!arm64_reloc_rela_apply(&r,image)&&image[4]==FILL,
		"an unsupported type is refused and leaves the slot alone");
	image_fill(image);
	table[0]=rela(5,0,R_AARCH64_RELATIVE,(int64_t)VIRT_KERNEL_START+0x80);
	table[1]=rela(6,7,R_AARCH64_GLOB_DAT,0);
	table[2]=rela(7,0,R_AARCH64_RELATIVE,(int64_t)VIRT_KERNEL_START+0x100);
	do_reloc_rela(NULL,image,table,table+ARRAY_SIZE(table));
	check(image[5]==(uint64_t)image+0x80&&image[6]==0&&image[7]==(uint64_t)image+0x100,
		"a relocation table mixing RELATIVE and GLOB_DAT is applied in full");
	image_fill(image);
	do_reloc_rela(image,image,table,table+ARRAY_SIZE(table));
	check(image[5]==FILL&&image[6]==0&&image[7]==FILL,
		"an image already at its address skips RELATIVE but still resolves absolute entries");
	log_info("relocator self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_reloc,"arm64-reloc","arm64 early relocator",arm64_reloc_selftest,SELFTEST_DEFAULT);
