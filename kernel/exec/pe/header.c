/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"parse-private.h"
#include<te.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool power_of_two(uint32_t value){
	return value&&!(value&(value-1));
}

bool pe_range_valid(uint64_t start,uint64_t size,uint64_t limit){
	return start<=limit&&size<=limit-start;
}

int pe_read_header(const pe_reader*reader,uint64_t offset,void*buffer,size_t size){
	if(!pe_range_valid(offset,size,reader->size))return ENOEXEC;
	return reader->read(reader->context,offset,buffer,size);
}

int pe_validate_sections(const pe_reader*reader,const pe_image*image,uint32_t file_alignment){
	bool entry=false;
	for(size_t i=0;i<image->section_count;i++){
		const pe_section_header*s=&image->sections[i];
		uint64_t extent=MAX(s->misc.virtual_size,s->raw_data_size);
		uint64_t start=s->virtual_address;
		if(!extent)continue;
		if(start<image->headers_size||!pe_range_valid(start,extent,image->size))return ENOEXEC;
		if(image->format==PE_IMAGE_PE&&start%image->alignment)return ENOEXEC;
		if(s->raw_data_size){
			if(s->raw_data_ptr<image->headers_size||s->raw_data_ptr%file_alignment)return ENOEXEC;
			if(!pe_range_valid(s->raw_data_ptr,s->raw_data_size,reader->size))return ENOEXEC;
		}
		for(size_t j=0;j<i;j++){
			const pe_section_header*p=&image->sections[j];
			uint64_t other=MAX(p->misc.virtual_size,p->raw_data_size);
			if(other&&start<(uint64_t)p->virtual_address+other&&p->virtual_address<start+extent)return ENOEXEC;
		}
		if((s->flags&PE_SCN_MEM_EXECUTE)&&image->entry>=start&&image->entry-start<s->raw_data_size)entry=true;
	}
	return entry?0:ENOEXEC;
}

void pe_image_close(pe_image*image){
	if(!image)return;
	free(image->sections);
	memset(image,0,sizeof(*image));
}

int pe_image_parse(const pe_reader*reader,pe_image*image){
	int r;
	uint8_t dos[64];
	uint32_t offset;
	uint64_t optional,sections;
	pe_file_header head;
	pe_opt_header_common common;
	pe_opt_header_pe64 opt={0};
	size_t prefix=offsetof(pe_opt_header_pe64,data_dir);
	if(!reader||!reader->read||!image)return EINVAL;
	memset(image,0,sizeof(*image));
	uint16_t signature=0;
	if((r=pe_read_header(reader,0,&signature,sizeof(signature))))return r;
	if(signature==TE_IMAGE_SIGNATURE)return pe_image_parse_te(reader,image);
	if((r=pe_read_header(reader,0,dos,sizeof(dos))))return r;
	if(dos[0]!='M'||dos[1]!='Z')return ENOEXEC;
	memcpy(&offset,dos+60,sizeof(offset));
	if(offset<sizeof(dos))return ENOEXEC;
	if((r=pe_read_header(reader,offset,&head,sizeof(head))))return r;
	if(head.magic.u32!=PE_MAGIC||head.machine!=MACHINE_ARM64||!(head.flags&PE_FLAG_EXECUTABLE_IMAGE))return ENOEXEC;
	if(!head.sections_cnt||head.sections_cnt>PE_SECTION_LIMIT||head.opt_hdr_size<sizeof(common)+prefix)return ENOEXEC;
	optional=(uint64_t)offset+sizeof(head);
	if(!pe_range_valid(optional,head.opt_hdr_size,reader->size))return ENOEXEC;
	if((r=pe_read_header(reader,optional,&common,sizeof(common))))return r;
	if(common.magic!=PE64_MAGIC)return ENOEXEC;
	if((r=pe_read_header(reader,optional+sizeof(common),&opt,prefix)))return r;
	if(opt.data_dir_size>ARRAY_SIZE(opt.data_dir))return ENOEXEC;
	if(opt.data_dir_size*sizeof(pe_data_dir)>head.opt_hdr_size-sizeof(common)-prefix)return ENOEXEC;
	if(opt.data_dir_size&&(r=pe_read_header(reader,optional+sizeof(common)+prefix,opt.data_dir,opt.data_dir_size*sizeof(pe_data_dir))))return r;
	if(opt.subsystem!=SUBSYS_EFI_APP&&opt.subsystem!=SUBSYS_EFI_BS_DXE&&opt.subsystem!=SUBSYS_EFI_RT_DXE)return ENOEXEC;
	if(!power_of_two(opt.section_align)||!power_of_two(opt.file_align)||opt.file_align>65536)return ENOEXEC;
	if(opt.section_align<opt.file_align)return ENOEXEC;
	if(opt.section_align<4096){
		if(opt.file_align!=opt.section_align)return ENOEXEC;
	}else if(opt.file_align<512)return ENOEXEC;
	if(!opt.image_size||opt.image_size%opt.section_align||opt.headers_size>opt.image_size)return ENOEXEC;
	if(opt.headers_size%opt.file_align||opt.image_base>UINT64_MAX-opt.image_size)return ENOEXEC;
	if(common.entrypoint>=opt.image_size||common.entrypoint%4)return ENOEXEC;
	sections=optional+head.opt_hdr_size;
	if(!pe_range_valid(sections,(uint64_t)head.sections_cnt*sizeof(pe_section_header),opt.headers_size))return ENOEXEC;
	if(opt.headers_size>reader->size)return ENOEXEC;
	/* EFI uses native protocols rather than Windows imports or TLS startup. */
	if(opt.data_dir[PE_DIRECTORY_IMPORT].size||opt.data_dir[PE_DIRECTORY_TLS].size||opt.data_dir[PE_DIRECTORY_DELAY_IMPORT].size)return ENOTSUP;
	const pe_directory_index directories[]={PE_DIRECTORY_BASE_RELOCATION,PE_DIRECTORY_RESOURCE};
	for(size_t i=0;i<ARRAY_SIZE(directories);i++){
		pe_data_dir directory=opt.data_dir[directories[i]];
		if(!pe_range_valid(directory.virt_addr,directory.size,opt.image_size))return ENOEXEC;
		if((directory.size!=0)!=(directory.virt_addr!=0))return ENOEXEC;
	}
	image->preferred_base=opt.image_base;
	image->size=opt.image_size;
	image->headers_size=opt.headers_size;
	image->entry=common.entrypoint;
	image->alignment=opt.section_align;
	image->subsystem=opt.subsystem;
	image->section_count=head.sections_cnt;
	image->relocations_stripped=(head.flags&PE_FLAG_RELOCS_STRIPPED)!=0;
	image->relocations=opt.data_dir[PE_DIRECTORY_BASE_RELOCATION];
	image->resources=opt.data_dir[PE_DIRECTORY_RESOURCE];
	image->sections=malloc((size_t)head.sections_cnt*sizeof(pe_section_header));
	if(!image->sections){
		r=ENOMEM;
		goto fail;
	}
	if((r=pe_read_header(reader,sections,image->sections,(size_t)head.sections_cnt*sizeof(pe_section_header))))goto fail;
	if((r=pe_validate_sections(reader,image,opt.file_align)))goto fail;
	return 0;
fail:
	pe_image_close(image);
	return r;
}
