/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"parse-private.h"
#include<te.h>
#include<errno.h>
#include<stdlib.h>

int pe_image_parse_te(const pe_reader*reader,pe_image*image){
	te_image_header header;
	int result=pe_read_header(reader,0,&header,sizeof(header));
	if(result)return result;
	if(header.signature!=TE_IMAGE_SIGNATURE||header.machine!=MACHINE_ARM64||
		!header.sections||header.sections>PE_SECTION_LIMIT||header.stripped_size<=sizeof(header))return ENOEXEC;
	if(header.subsystem!=SUBSYS_EFI_APP&&header.subsystem!=SUBSYS_EFI_BS_DXE&&header.subsystem!=SUBSYS_EFI_RT_DXE)return ENOEXEC;
	uint32_t bias=header.stripped_size-sizeof(header);
	if(header.code_base<=header.stripped_size||header.entry<bias||header.entry%4)return ENOEXEC;
	uint32_t headers_size=header.code_base-bias;
	size_t sections_size=(size_t)header.sections*sizeof(pe_section_header);
	if(!pe_range_valid(sizeof(header),sections_size,headers_size)||headers_size>reader->size)return ENOEXEC;
	if(header.image_base>UINT64_MAX-bias)return ENOEXEC;
	image->format=PE_IMAGE_TE;
	image->rva_bias=bias;
	image->preferred_base=header.image_base+bias;
	image->alignment=4096;
	image->headers_size=headers_size;
	image->entry=header.entry-bias;
	image->subsystem=header.subsystem;
	image->section_count=header.sections;
	image->sections=malloc(sections_size);
	if(!image->sections){
		result=ENOMEM;
		goto fail;
	}
	if((result=pe_read_header(reader,sizeof(header),image->sections,sections_size)))goto fail;
	uint64_t size=headers_size;
	uint32_t previous=0;
	for(size_t i=0;i<image->section_count;i++){
		pe_section_header*section=image->sections+i;
		uint64_t extent=MAX(section->misc.virtual_size,section->raw_data_size);
		if(section->virtual_address<bias||(i&&section->virtual_address<previous))goto malformed;
		previous=section->virtual_address;
		section->virtual_address-=bias;
		if(section->raw_data_size){
			if(section->raw_data_ptr<bias)goto malformed;
			section->raw_data_ptr-=bias;
		}
		size=MAX(size,(uint64_t)section->virtual_address+extent);
	}
	if(size>UINT32_MAX||image->preferred_base>UINT64_MAX-size||image->entry>=size)goto malformed;
	image->size=size;
	if((result=pe_validate_sections(reader,image,1)))goto fail;
	for(unsigned i=0;i<TE_DIRECTORY_COUNT;i++){
		pe_data_dir directory=header.directories[i];
		/* GenFw encodes movable position-independent TE as nonzero RVA/size0;
		 * both zero denotes stripped relocation information instead. */
		if(!directory.size){
			if(i==TE_DIRECTORY_RELOCATION)image->relocations_stripped=!directory.virt_addr;
			if(directory.virt_addr&&(directory.virt_addr<bias||directory.virt_addr-bias>=size))goto malformed;
			continue;
		}
		if(directory.virt_addr<bias)goto malformed;
		directory.virt_addr-=bias;
		if(!pe_range_valid(directory.virt_addr,directory.size,size))goto malformed;
		if(i==TE_DIRECTORY_RELOCATION)image->relocations=directory;
	}
	return 0;
malformed:
	result=ENOEXEC;
fail:
	pe_image_close(image);
	return result;
}
