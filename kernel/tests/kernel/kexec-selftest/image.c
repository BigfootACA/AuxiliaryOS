/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-test-private.h"
#include<kernel/fs/filesystem.h>

typedef struct linux_image_header{
	uint32_t code[2];
	uint64_t text_offset;
	uint64_t image_size;
	uint64_t flags;
	uint64_t reserved[3];
	uint32_t magic;
	uint32_t pe_offset;
}cdecl_attr_packed linux_image_header;

static_assert(sizeof(linux_image_header)==64,"test Linux Image header ABI");

typedef enum linux_image_test_flag{
	LINUX_IMAGE_BIG_ENDIAN=0x01,
	LINUX_IMAGE_PAGE_4K=0x02,
	LINUX_IMAGE_ANY_BASE=0x08,
	LINUX_IMAGE_RESERVED_FLAG=0x10,
}linux_image_test_flag;

static void native_image_test(void){
	file*image=NULL;
	if(file_open(NULL,&image,"/efi/linux-image",FILE_READ))return;
	linux_image_header header;
	size_t read=0,file_size=0,size=0;
	kexec_target target={0};
	int error=file_get_size(image,&file_size);
	if(!error)error=file_read(image,&header,sizeof(header),&read);
	file_close(image);
	if(!kexec_check(!error&&read==sizeof(header),"read the actual unmodified Linux EFI Image header"))return;
	uint64_t address=UINT64_C(0x40200000)+header.text_offset;
	error=kexec_arm64_image_target(&header,file_size,address,UINT64_C(0x41000000),&target,&size);
	kexec_check(!error&&size>=file_size&&target.pc==address,"actual Linux header provides a provable full physical image extent");
	if(!error)log_debug("kexec actual Linux Image header accepted: file %zu memory %zu",file_size,size);
}

void kexec_test_image(void){
	linux_image_header header={
		.text_offset=UINT64_C(0x80000),
		.image_size=UINT64_C(0x200000),
		.flags=LINUX_IMAGE_PAGE_4K|LINUX_IMAGE_ANY_BASE,
		.magic=UINT32_C(0x644d5241),
	};
	kexec_target target={0},saved;
	size_t size=0;
	uint64_t address=UINT64_C(0x40080000),dtb=UINT64_C(0x41000000);
	kexec_check(!kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size),"parse Linux ARM64 Image header and physical placement");
	kexec_check(size==header.image_size&&target.pc==address&&target.kind==KEXEC_ENTRY_ARM64_IMAGE,"use the full Image extent including BSS");
	kexec_check(
		target.level==KEXEC_LEVEL_EL1&&target.registers[0]==dtb&&!target.registers[1]&&!target.registers[2]&&!target.registers[3],
		"raw Linux entry sets x0 DTB and clears x1 through x3"
	);
	saved=target;
	kexec_check(kexec_arm64_image_target(&header,sizeof(header)-1,address,dtb,&target,&size)==EINVAL,"reject a truncated Image header");
	kexec_check(
		kexec_arm64_image_target(&header,PAGE_SIZE,address+PAGE_SIZE,dtb,&target,&size)==EINVAL,
		"Image text offset must originate from a two-MiB aligned base"
	);
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb+1,&target,&size)==EINVAL,"raw Linux FDT pointer must be eight-byte aligned");
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,UINT64_C(1)<<48,dtb,&target,&size)!=0,"Image extent must fit within ARM64's physical address limit");
	header.magic=0;
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOEXEC,"reject foreign executable formats");
	header.magic=UINT32_C(0x644d5241);
	header.flags|=LINUX_IMAGE_BIG_ENDIAN;
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOTSUP,"reject unsupported big-endian Image explicitly");
	header.flags=LINUX_IMAGE_RESERVED_FLAG;
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOEXEC,"reject reserved Image flag bits");
	header.flags=LINUX_IMAGE_PAGE_4K|LINUX_IMAGE_ANY_BASE;
	header.reserved[1]=1;
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOEXEC,"reserved Linux Image header words must be zero");
	header.reserved[1]=0;
	header.image_size=0;
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOTSUP,"legacy size-zero Image cannot silently omit its unbounded BSS");
	header.image_size=sizeof(header);
	kexec_check(kexec_arm64_image_target(&header,PAGE_SIZE,address,dtb,&target,&size)==ENOEXEC,"Image memory extent cannot truncate the source file");
	kexec_check(!memcmp(&target,&saved,sizeof(target)),"parse errors leave caller's entry context unchanged");
	native_image_test();
}
