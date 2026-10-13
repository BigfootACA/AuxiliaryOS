/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<elf.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/tests/selftest.h>

#define QCOM_MDT_TEST_PROGRAMS 3U
#define QCOM_MDT_TEST_HASH_SIZE 4U
#define QCOM_MDT_TEST_HEADER_SIZE (sizeof(Elf32_Ehdr)+QCOM_MDT_TEST_PROGRAMS*sizeof(Elf32_Phdr))
#define QCOM_MDT_TEST_IMAGE_SIZE (QCOM_MDT_TEST_HEADER_SIZE+QCOM_MDT_TEST_HASH_SIZE)

typedef union qcom_mdt_test_image{
	Elf32_Ehdr alignment;
	uint8_t bytes[QCOM_MDT_TEST_IMAGE_SIZE];
}qcom_mdt_test_image;

static void qcom_mdt_build_test_image(qcom_mdt_test_image*image){
	Elf32_Ehdr*header=(Elf32_Ehdr*)image->bytes;
	Elf32_Phdr*programs=(Elf32_Phdr*)(image->bytes+sizeof(*header));
	memzero(image,sizeof(*image));
	memcpy(header->e_ident,ELFMAG,SELFMAG);
	header->e_ident[EI_CLASS]=ELFCLASS32;
	header->e_ident[EI_DATA]=ELFDATA2LSB;
	header->e_ident[EI_VERSION]=EV_CURRENT;
	header->e_version=EV_CURRENT;
	header->e_ehsize=sizeof(*header);
	header->e_phoff=sizeof(*header);
	header->e_phentsize=sizeof(*programs);
	header->e_phnum=QCOM_MDT_TEST_PROGRAMS;
	header->e_shentsize=sizeof(Elf32_Shdr);
	programs[0].p_type=PT_NULL;
	programs[0].p_filesz=QCOM_MDT_TEST_HEADER_SIZE;
	programs[1].p_type=PT_LOAD;
	programs[1].p_offset=QCOM_MDT_TEST_HEADER_SIZE;
	programs[1].p_filesz=QCOM_MDT_TEST_HASH_SIZE;
	programs[1].p_memsz=QCOM_MDT_TEST_HASH_SIZE;
	programs[1].p_flags=QCOM_MDT_TYPE_HASH;
	programs[2].p_type=PT_LOAD;
	programs[2].p_paddr=0x8000U;
	programs[2].p_memsz=0x1800U;
	programs[2].p_flags=QCOM_MDT_RELOCATABLE;
	image->bytes[QCOM_MDT_TEST_HEADER_SIZE+0U]=0x12;
	image->bytes[QCOM_MDT_TEST_HEADER_SIZE+1U]=0x34;
	image->bytes[QCOM_MDT_TEST_HEADER_SIZE+2U]=0x56;
	image->bytes[QCOM_MDT_TEST_HEADER_SIZE+3U]=0x78;
}

static int qcom_mdt_selftest(void){
	qcom_mdt_test_image image;
	firmware fw;
	qcom_mdt_info info;
	device dev={0};
	void*metadata=NULL;
	size_t metadata_size=0;
	size_t image_size=0;
	int r;
	qcom_mdt_build_test_image(&image);
	fw=(firmware){.data=image.bytes,.size=sizeof(image.bytes)};
	if((r=qcom_mdt_get_info(&fw,&info))!=0)return r;
	if(info.minimum!=0x8000U||info.maximum!=0xa000U||info.loadable_segments!=1U||!info.relocatable)return EIO;
	if((r=qcom_mdt_get_size(&fw,&image_size))!=0)return r;
	if(image_size!=0x2000U)return EIO;
	if((r=qcom_mdt_read_metadata(&dev,&fw,"test.mdt",&metadata,&metadata_size))!=0)return r;
	if(metadata_size!=sizeof(image.bytes)||memcmp(metadata,image.bytes,sizeof(image.bytes)))r=EIO;
	free(metadata);
	if(r)return r;
	((Elf32_Ehdr*)image.bytes)->e_ident[EI_VERSION]=EV_NONE;
	if((r=qcom_mdt_get_info(&fw,&info))!=0)return r;
	((Elf32_Ehdr*)image.bytes)->e_version=EV_NONE;
	return qcom_mdt_get_info(&fw,&info)==EINVAL?0:EIO;
}

REGISTER_DRIVER_SELFTEST(qcom_mdt,"qcom-mdt","Qualcomm MDT parser self test",qcom_mdt_selftest,SELFTEST_DEFAULT);
