/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pe-test"
#include<kernel/task/pe-load.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

#define FIXTURE_SIZE 0x600U
#define IMAGE_SIZE 0x3000U
#define PREFERRED_BASE 0x40000000ULL

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int fixture_read(void*context,uint64_t offset,void*buffer,size_t size){
	if(offset>FIXTURE_SIZE||size>FIXTURE_SIZE-offset)return EIO;
	memcpy(buffer,(uint8_t*)context+offset,size);
	return 0;
}

static pe_opt_header_pe64*fixture_optional(uint8_t*data){
	return (pe_opt_header_pe64*)(data+64+sizeof(pe_file_header)+sizeof(pe_opt_header_common));
}

static pe_section_header*fixture_sections(uint8_t*data){
	return (pe_section_header*)(data+64+sizeof(pe_file_header)+sizeof(pe_opt_header_common)+sizeof(pe_opt_header_pe64));
}

static void fixture_init(uint8_t*data){
	pe_file_header*header=(pe_file_header*)(data+64);
	pe_opt_header_common*common=(pe_opt_header_common*)(header+1);
	pe_opt_header_pe64*opt=fixture_optional(data);
	pe_section_header*section=fixture_sections(data);
	pe_relocation_base*block=(pe_relocation_base*)(data+0x500);
	uint32_t offset=64;
	uint64_t pointer=PREFERRED_BASE+0x1010;
	uint16_t relocations[]={PE_REL_DIR64<<12|0x20,PE_REL_ABSOLUTE<<12};
	memset(data,0,FIXTURE_SIZE);
	data[0]='M',data[1]='Z';
	memcpy(data+60,&offset,sizeof(offset));
	header->magic.u32=PE_MAGIC;
	header->machine=MACHINE_ARM64;
	header->sections_cnt=2;
	header->opt_hdr_size=sizeof(*common)+sizeof(*opt);
	header->flags=PE_FLAG_EXECUTABLE_IMAGE;
	common->magic=PE64_MAGIC;
	common->entrypoint=0x1000;
	opt->image_base=PREFERRED_BASE;
	opt->image_size=IMAGE_SIZE;
	opt->headers_size=0x200;
	opt->section_align=0x1000;
	opt->file_align=0x200;
	opt->subsystem=SUBSYS_EFI_APP;
	opt->data_dir_size=16;
	opt->data_dir[PE_DIRECTORY_BASE_RELOCATION]=(pe_data_dir){0x2100,12};
	section[0]=(pe_section_header){
		.name=".text",
		.misc.virtual_size=0x200,
		.virtual_address=0x1000,
		.raw_data_size=0x200,
		.raw_data_ptr=0x200,
		.flags=PE_SCN_MEM_READ|PE_SCN_MEM_EXECUTE,
	};
	section[1]=(pe_section_header){
		.name=".data",
		.misc.virtual_size=0x300,
		.virtual_address=0x2000,
		.raw_data_size=0x200,
		.raw_data_ptr=0x400,
		.flags=PE_SCN_MEM_READ|PE_SCN_MEM_WRITE,
	};
	data[0x200]=0xC0;
	memcpy(data+0x420,&pointer,sizeof(pointer));
	block->virtual_address=0x2000;
	block->block_size=12;
	memcpy(data+0x508,relocations,sizeof(relocations));
}

static void parser_tests(uint8_t*data){
	pe_reader reader={.read=fixture_read,.context=data,.size=FIXTURE_SIZE};
	pe_image image={0};
	uint32_t offset;
	fixture_init(data);
	check(pe_image_parse(&reader,&image)==0,"parse an ARM64 EFI application");
	check(image.size==IMAGE_SIZE&&image.section_count==2&&image.entry==0x1000,"report the validated image layout");
	pe_image_close(&image);
	check(!image.sections&&!image.size,"release PE parser metadata");
	reader.size=63;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"reject truncated DOS headers");
	reader.size=FIXTURE_SIZE;
	offset=UINT32_MAX;
	memcpy(data+60,&offset,sizeof(offset));
	check(pe_image_parse(&reader,&image)==ENOEXEC,"reject an out-of-range PE offset");
	fixture_init(data);
	((pe_file_header*)(data+64))->machine=MACHINE_AMD64;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"reject foreign-architecture EFI images");
	fixture_init(data);
	fixture_optional(data)->data_dir_size=17;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"bound optional directory counts");
	fixture_init(data);
	fixture_optional(data)->headers_size=0x100;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"require the section table inside the headers");
	fixture_init(data);
	fixture_sections(data)[1].virtual_address=0x1000;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"reject overlapping mapped sections");
	check(!image.sections,"clean up metadata after section validation fails");
	fixture_init(data);
	fixture_sections(data)[0].flags=PE_SCN_MEM_READ;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"require executable entry backing");
	fixture_init(data);
	fixture_sections(data)[1].raw_data_ptr=0x600;
	check(pe_image_parse(&reader,&image)==ENOEXEC,"reject truncated section data");
	fixture_init(data);
	fixture_optional(data)->data_dir[PE_DIRECTORY_IMPORT]=(pe_data_dir){0x2000,16};
	check(pe_image_parse(&reader,&image)==ENOTSUP,"do not silently ignore Windows imports");
	fixture_init(data);
	fixture_optional(data)->data_dir[PE_DIRECTORY_RESOURCE]=(pe_data_dir){0x2000,0};
	check(pe_image_parse(&reader,&image)==ENOEXEC,"resource directory address and length must both be present");
	fixture_init(data);
	fixture_optional(data)->data_dir[PE_DIRECTORY_RESOURCE]=(pe_data_dir){IMAGE_SIZE-4,16};
	check(pe_image_parse(&reader,&image)==ENOEXEC,"resource data directory is bounded by image size");
	for(unsigned subsystem=PE_SUBSYS_EFI_BS_DXE;subsystem<=PE_SUBSYS_EFI_RT_DXE;subsystem++){
		fixture_init(data);
		fixture_optional(data)->subsystem=subsystem;
		check(pe_image_parse(&reader,&image)==0,"recognize boot-service and runtime EFI drivers");
		pe_image_close(&image);
	}
}

static void relocation_tests(uint8_t*data,uint8_t*mapped){
	pe_reader reader={.read=fixture_read,.context=data,.size=FIXTURE_SIZE};
	pe_image image={0};
	uint64_t pointer=0;
	uint16_t entry;
	fixture_init(data);
	check(pe_image_parse(&reader,&image)==0,"parse relocation fixture");
	if(!image.sections)return;
	memset(mapped,0xA5,IMAGE_SIZE);
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE+0x100000)==0,"load and relocate an ARM64 image");
	memcpy(&pointer,mapped+0x2020,sizeof(pointer));
	check(pointer==PREFERRED_BASE+0x101010,"apply 64-bit base relocation");
	check(mapped[0]=='M'&&mapped[0x1000]==0xC0,"copy headers and sections at their RVAs");
	check(mapped[0x2200]==0&&mapped[0x22FF]==0&&mapped[0xFFF]==0,"zero BSS and section gaps");
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE-1,PREFERRED_BASE)==E2BIG,"enforce destination capacity");
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,UINT64_MAX-0xFFF)==EINVAL,"reject overflowing destination addresses");
	entry=PE_REL_HIGHLOW<<12|0x20;
	memcpy(data+0x508,&entry,sizeof(entry));
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE)==ENOEXEC,"validate relocation types even at the preferred base");
	entry=PE_REL_DIR64<<12|0xFFC;
	memcpy(data+0x508,&entry,sizeof(entry));
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE+0x100000)==ENOEXEC,"reject relocation writes beyond section backing");
	fixture_init(data);
	((pe_relocation_base*)(data+0x500))->block_size=0;
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE)==ENOEXEC,"reject zero-length relocation blocks without looping");
	fixture_init(data);
	((pe_relocation_base*)(data+0x500))->block_size=16;
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE)==ENOEXEC,"bound relocation blocks to the directory");
	image.relocations_stripped=true;
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE+0x100000)==ENOEXEC,"refuse to move an image with stripped relocations");
	fixture_init(data);
	image.relocations=(pe_data_dir){0};
	image.relocations_stripped=false;
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE+0x100000)==0,"allow position-independent images without a relocation directory");
	image.relocations_stripped=true;
	check(pe_image_load(&reader,&image,mapped,IMAGE_SIZE,PREFERRED_BASE+0x100000)==ENOEXEC,"a missing directory does not override the stripped-relocations flag");
	pe_image_close(&image);
}

static int pe_selftest(void){
	uint8_t*data=malloc(FIXTURE_SIZE),*mapped=malloc(IMAGE_SIZE);
	passed=failed=0;
	if(!data||!mapped){
		free(data),free(mapped);
		return ENOMEM;
	}
	parser_tests(data);
	relocation_tests(data,mapped);
	free(data),free(mapped);
	log_info("PE self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pe,"pe","ARM64 PE image self test",pe_selftest,SELFTEST_DEFAULT);
