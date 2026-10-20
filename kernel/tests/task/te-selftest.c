/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "te-test"
#include<kernel/task/pe-load.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<te.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define TE_TEST_CAPACITY 0x3000U
#define TE_TEST_BIAS 0x1b0U
#define TE_TEST_BASE UINT64_C(0x40000000)

static unsigned passed,failed;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static int read_fixture(void*context,uint64_t offset,void*buffer,size_t size){
	if(offset>TE_TEST_CAPACITY||size>TE_TEST_CAPACITY-offset)return EIO;
	memcpy(buffer,(uint8_t*)context+offset,size);
	return 0;
}

static te_image_header*fixture(uint8_t*data){
	memzero(data,TE_TEST_CAPACITY);
	te_image_header*header=(void*)data;
	*header=(te_image_header){
		.signature=TE_IMAGE_SIGNATURE,
		.machine=MACHINE_ARM64,
		.sections=2,
		.subsystem=SUBSYS_EFI_APP,
		.stripped_size=TE_TEST_BIAS+sizeof(*header),
		.entry=0x1000,
		.code_base=0x1000,
		.image_base=TE_TEST_BASE,
		.directories={[TE_DIRECTORY_RELOCATION]={0x2100,12}},
	};
	pe_section_header*section=(void*)(header+1);
	section[0]=(pe_section_header){
		.name=".text",
		.misc.virtual_size=0x200,
		.virtual_address=0x1000,
		.raw_data_size=0x200,
		.raw_data_ptr=0x1000,
		.flags=PE_SCN_MEM_READ|PE_SCN_MEM_EXECUTE,
	};
	section[1]=(pe_section_header){
		.name=".data",
		.misc.virtual_size=0x300,
		.virtual_address=0x2000,
		.raw_data_size=0x200,
		.raw_data_ptr=0x2000,
		.flags=PE_SCN_MEM_READ|PE_SCN_MEM_WRITE,
	};
	uint64_t pointer=TE_TEST_BASE+0x1010;
	memcpy(data+0x2020-TE_TEST_BIAS,&pointer,sizeof(pointer));
	pe_relocation_base block={0x2000,12};
	uint16_t records[]={PE_REL_DIR64<<12|0x20,PE_REL_ABSOLUTE<<12};
	memcpy(data+0x2100-TE_TEST_BIAS,&block,sizeof(block));
	memcpy(data+0x2108-TE_TEST_BIAS,records,sizeof(records));
	data[0x1000-TE_TEST_BIAS]=0xc0;
	return header;
}

static void malformed(uint8_t*data,pe_reader*reader){
	pe_image image={0};
	te_image_header*header=fixture(data);
	header->stripped_size=sizeof(*header);
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject TE stripped-size underflow");
	header=fixture(data);
	header->code_base=header->stripped_size;
	check(pe_image_parse(reader,&image)==ENOEXEC,"require the original code base after stripped headers");
	header=fixture(data);
	header->sections=0;
	check(pe_image_parse(reader,&image)==ENOEXEC,"require actual TE sections");
	header=fixture(data);
	header->machine=MACHINE_AMD64;
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject a foreign TE machine");
	header=fixture(data);
	header->image_base=UINT64_MAX-TE_TEST_BIAS+1;
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject overflowing preferred TE origins");
	header=fixture(data);
	pe_section_header*sections=(void*)(header+1);
	sections[0].raw_data_ptr=TE_TEST_BIAS-1;
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject stripped file-offset underflow");
	header=fixture(data);
	sections=(void*)(header+1);
	sections[1].virtual_address=0x1100;
	check(pe_image_parse(reader,&image)==ENOEXEC&&!image.sections,"reject overlapping sections and release metadata");
	header=fixture(data);
	header->entry=0x2250;
	check(pe_image_parse(reader,&image)==ENOEXEC,"require file-backed executable TE entry");
	header=fixture(data);
	header->directories[TE_DIRECTORY_RELOCATION]=(pe_data_dir){TE_TEST_BIAS-1,12};
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject relocation-directory RVA underflow");
	fixture(data);
	reader->size=sizeof(*header)-1;
	check(pe_image_parse(reader,&image)==ENOEXEC,"reject a truncated TE header");
	reader->size=0x80;
	check(pe_image_parse(reader,&image)==ENOEXEC,"bound retained header bytes by the actual file");
	reader->size=TE_TEST_CAPACITY;
}

static int te_selftest(void){
	uint8_t*data=malloc(TE_TEST_CAPACITY),*mapped=malloc(TE_TEST_CAPACITY);
	if(!data||!mapped){
		free(data),free(mapped);
		return ENOMEM;
	}
	passed=failed=0;
	pe_reader reader={read_fixture,data,TE_TEST_CAPACITY};
	pe_image image={0};
	fixture(data);
	if(!check(!pe_image_parse(&reader,&image),"parse a real TE layout with an original-RVA relocation table"))goto done;
	check(image.format==PE_IMAGE_TE&&image.rva_bias==TE_TEST_BIAS&&image.preferred_base==TE_TEST_BASE+TE_TEST_BIAS&&
		image.entry==0x1000-TE_TEST_BIAS&&image.size==0x2300-TE_TEST_BIAS,"normalize headers, extent, entry and preferred origin");
	uint64_t address=TE_TEST_BASE+0x100000+TE_TEST_BIAS,value=0;
	check(!pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,address),"load TE at the matching page residue");
	memcpy(&value,mapped+0x2020-TE_TEST_BIAS,sizeof(value));
	check(value==TE_TEST_BASE+0x101010,"relocate using original block RVAs and normalized destination offsets");
	te_image_header loaded;
	memcpy(&loaded,mapped,sizeof(loaded));
	check(loaded.image_base==address-TE_TEST_BIAS&&loaded.signature==TE_IMAGE_SIGNATURE,"publish relocated TE ImageBase in the actual loaded header");
	check(mapped[0x1000-TE_TEST_BIAS]==0xc0&&!mapped[0x22ff-TE_TEST_BIAS],"copy text and zero the actual BSS tail");
	check(pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,address+4)==EINVAL,"reject origins that would break ARM64 page-relative references");
	check(pe_image_load(&reader,&image,mapped,image.size-1,address)==E2BIG,"bound TE destination capacity");
	pe_relocation_base block={0,12};
	memcpy(data+0x2100-TE_TEST_BIAS,&block,sizeof(block));
	check(pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,address)==ENOEXEC,"reject fixups targeting stripped virtual bytes");
	pe_image_close(&image);
	te_image_header*header=fixture(data);
	header->directories[TE_DIRECTORY_RELOCATION]=(pe_data_dir){0x2200,0};
	check(!pe_image_parse(&reader,&image)&&!image.relocations_stripped&&
		!pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,address),"accept the upstream position-independent relocation sentinel");
	pe_image_close(&image);
	header=fixture(data);
	header->directories[TE_DIRECTORY_RELOCATION]=(pe_data_dir){0};
	check(!pe_image_parse(&reader,&image)&&image.relocations_stripped&&
		pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,address)==ENOEXEC,"a stripped TE cannot be moved");
	check(!pe_image_load(&reader,&image,mapped,TE_TEST_CAPACITY,image.preferred_base),"allow a stripped TE at its exact preferred origin");
	pe_image_close(&image);
	malformed(data,&reader);
done:
	pe_image_close(&image);
	free(data),free(mapped);
	log_info("TE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(te,"te","ARM64 PI TE parsing, geometry and relocation",te_selftest,SELFTEST_DEFAULT);
