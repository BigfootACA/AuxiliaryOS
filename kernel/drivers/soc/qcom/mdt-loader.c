/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm MDT firmware parser, adapted from Linux mdt_loader.c.
 */

#define TAG "qcom-mdt"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<elf.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

#define QCOM_MDT_NAME_MAX 1024U

typedef struct mdt_image{
	const Elf32_Ehdr*header;
	const Elf32_Phdr*programs;
	size_t program_end;
}mdt_image;

static bool add_overflow_size(size_t a,size_t b,size_t*out){
	if(unlikely(a>SIZE_MAX-b))return true;
	*out=a+b;
	return false;
}

static bool mul_overflow_size(size_t a,size_t b,size_t*out){
	if(unlikely(a&&b>SIZE_MAX/a))return true;
	*out=a*b;
	return false;
}

static int mdt_validate(const firmware*fw,mdt_image*image){
	const Elf32_Ehdr*header;
	size_t bytes;
	size_t end;
	if(unlikely(!fw||!fw->data||!image||fw->size<sizeof(*header)))return EINVAL;
	header=(const Elf32_Ehdr*)fw->data;
	if(
		unlikely(
			memcmp(header->e_ident,ELFMAG,SELFMAG)!=0||header->e_ident[EI_CLASS]!=ELFCLASS32||
			header->e_ident[EI_DATA]!=ELFDATA2LSB||header->e_version!=EV_CURRENT||
			header->e_ehsize!=sizeof(*header)||!header->e_phnum||header->e_phnum==PN_XNUM||header->e_phentsize!=sizeof(Elf32_Phdr)
		)
	)return EINVAL;
	if(unlikely(mul_overflow_size(header->e_phnum,sizeof(Elf32_Phdr),&bytes)))return EINVAL;
	if(unlikely(add_overflow_size(header->e_phoff,bytes,&end)||end>fw->size))return EINVAL;
	/* Qualcomm MDT images have no section table but retain the ELF32 entry size. */
	if(header->e_shnum){
		if(unlikely(header->e_shentsize!=sizeof(Elf32_Shdr)))return EINVAL;
		if(unlikely(mul_overflow_size(header->e_shnum,sizeof(Elf32_Shdr),&bytes)))return EINVAL;
		if(unlikely(add_overflow_size(header->e_shoff,bytes,&bytes)||bytes>fw->size))return EINVAL;
	}
	image->header=header;
	image->programs=(const Elf32_Phdr*)(fw->data+header->e_phoff);
	image->program_end=end;
	return 0;
}

static bool mdt_loadable(const Elf32_Phdr*program){
	return program->p_type==PT_LOAD&&program->p_memsz&&(program->p_flags&QCOM_MDT_TYPE_MASK)!=QCOM_MDT_TYPE_HASH;
}

static int mdt_image_bounds(
	const mdt_image*image,uint64_t*minimum,uint64_t*maximum,bool*relocatable
){
	uint64_t low=UINT64_MAX;
	uint64_t high=0;
	uint64_t end;
	bool relocate=false;
	for(unsigned index=0;index<image->header->e_phnum;index++){
		const Elf32_Phdr*program=&image->programs[index];
		if(!mdt_loadable(program))continue;
		if(unlikely(program->p_filesz>program->p_memsz))return EINVAL;
		end=(uint64_t)program->p_paddr+program->p_memsz;
		if(unlikely(end>UINT64_MAX-(PAGE_SIZE-1U)))return EOVERFLOW;
		end=round_up(end,PAGE_SIZE);
		low=MIN(low,(uint64_t)program->p_paddr);
		high=MAX(high,end);
		if(program->p_flags&QCOM_MDT_RELOCATABLE)relocate=true;
	}
	if(unlikely(low>=high))return EINVAL;
	if(minimum)*minimum=low;
	if(maximum)*maximum=high;
	if(relocatable)*relocatable=relocate;
	return 0;
}

static int mdt_segment_name(const char*firmware_name,unsigned segment,char*name,size_t capacity){
	size_t length;
	int written;
	if(unlikely(!firmware_name||!name||segment>99U))return EINVAL;
	length=strlen(firmware_name);
	if(unlikely(length<4U||length>=capacity))return EINVAL;
	memcpy(name,firmware_name,length-3U);
	written=snprintf(name+length-3U,capacity-(length-3U),"b%02u",segment);
	if(unlikely(written!=3))return ENAMETOOLONG;
	return 0;
}

static int mdt_load_split(
	void*destination,size_t expected,unsigned segment,const char*firmware_name,
	device*dev,const firmware*reference
){
	const firmware*part=NULL;
	char name[QCOM_MDT_NAME_MAX];
	int r;
	if(unlikely(!destination||!expected))return EINVAL;
	/* Segments follow the header file found, which a fallback may have renamed. */
	if(reference&&reference->name)firmware_name=reference->name;
	if((r=mdt_segment_name(firmware_name,segment,name,sizeof(name)))!=0)return r;
	r=request_firmware_into_buf_relative(reference,&part,name,dev,destination,expected);
	if(!r&&unlikely(part->size!=expected))r=EINVAL;
	if(r)dev_error(dev,"failed to load MDT segment %u (%s): %s",segment,name,strerror(r));
	release_firmware(part);
	return r;
}

int qcom_mdt_get_size(const firmware*fw,size_t*size){
	mdt_image image;
	uint64_t minimum;
	uint64_t maximum;
	int r;
	if(unlikely(!size))return EINVAL;
	*size=0;
	if((r=mdt_validate(fw,&image))!=0)return r;
	if((r=mdt_image_bounds(&image,&minimum,&maximum,NULL))!=0)return r;
	if(unlikely(maximum-minimum>SIZE_MAX))return EOVERFLOW;
	*size=(size_t)(maximum-minimum);
	return 0;
}

int qcom_mdt_get_info(const firmware*fw,qcom_mdt_info*info){
	mdt_image image;
	qcom_mdt_info parsed={0};
	int r;
	if(unlikely(!info))return EINVAL;
	if((r=mdt_validate(fw,&image))!=0)return r;
	r=mdt_image_bounds(&image,&parsed.minimum,&parsed.maximum,&parsed.relocatable);
	if(r)return r;
	for(unsigned index=0;index<image.header->e_phnum;index++)
		if(mdt_loadable(&image.programs[index]))parsed.loadable_segments++;
	if(unlikely(!parsed.loadable_segments))return ENODATA;
	*info=parsed;
	return 0;
}

int qcom_mdt_read_metadata(device*dev,const firmware*fw,const char*firmware_name,void**data,size_t*size){
	mdt_image image;
	const Elf32_Phdr*hash=NULL;
	void*metadata;
	size_t header_size;
	size_t hash_size;
	size_t total;
	size_t hash_offset;
	unsigned hash_index=0;
	int r;
	if(unlikely(!dev||!firmware_name||!data||!size))return EINVAL;
	*data=NULL;
	*size=0;
	if((r=mdt_validate(fw,&image))!=0)return r;
	if(unlikely(image.header->e_phnum<2U||image.programs[0].p_type==PT_LOAD))return EINVAL;
	for(unsigned index=1;index<image.header->e_phnum;index++){
		if((image.programs[index].p_flags&QCOM_MDT_TYPE_MASK)!=QCOM_MDT_TYPE_HASH)continue;
		hash=&image.programs[index];
		hash_index=index;
		break;
	}
	if(unlikely(!hash||!hash->p_filesz))return ENODATA;
	header_size=image.programs[0].p_filesz;
	hash_size=hash->p_filesz;
	if(unlikely(header_size>fw->size))return EINVAL;
	if(unlikely(add_overflow_size(header_size,hash_size,&total)))return EOVERFLOW;
	metadata=malloc(total);
	if(unlikely(!metadata))return ENOMEM;
	memcpy(metadata,fw->data,header_size);
	if(total==fw->size)hash_offset=header_size;
	else if((uint64_t)hash->p_offset+hash_size<=fw->size)hash_offset=hash->p_offset;
	else{
		r=mdt_load_split((uint8_t*)metadata+header_size,hash_size,hash_index,firmware_name,dev,fw);
		if(r)goto fail;
		*data=metadata;
		*size=total;
		return 0;
	}
	memcpy((uint8_t*)metadata+header_size,fw->data+hash_offset,hash_size);
	*data=metadata;
	*size=total;
	return 0;
fail:
	free(metadata);
	return r;
}

static bool mdt_is_split(const firmware*fw,const mdt_image*image){
	for(unsigned index=0;index<image->header->e_phnum;index++){
		const Elf32_Phdr*program=&image->programs[index];
		uint64_t end;
		if(!program->p_filesz)continue;
		end=(uint64_t)program->p_offset+program->p_filesz;
		if(program->p_offset>fw->size||end>fw->size)return true;
	}
	return false;
}

int qcom_mdt_load_no_init_cb(
	device*dev,const firmware*fw,const char*firmware_name,void*memory,uint64_t physical,size_t memory_size,
	uint64_t*relocation_base,qcom_mdt_segment_loaded callback,void*context
){
	mdt_image image;
	uint64_t minimum;
	uint64_t maximum;
	uint64_t relocation;
	uint64_t offset;
	uint64_t file_end;
	bool relocatable;
	bool split;
	int r;
	if(unlikely(!dev||!firmware_name||!memory||!memory_size))return EINVAL;
	if((r=mdt_validate(fw,&image))!=0)return r;
	if((r=mdt_image_bounds(&image,&minimum,&maximum,&relocatable))!=0)return r;
	(void)maximum;
	if(unlikely(physical>UINT64_MAX-memory_size))return EOVERFLOW;
	relocation=relocatable?minimum:physical;
	split=mdt_is_split(fw,&image);
	for(unsigned index=0;index<image.header->e_phnum;index++){
		const Elf32_Phdr*program=&image.programs[index];
		uint8_t*destination;
		if(!mdt_loadable(program))continue;
		if(unlikely((uint64_t)program->p_paddr<relocation))return EINVAL;
		offset=(uint64_t)program->p_paddr-relocation;
		if(unlikely(offset>memory_size||program->p_memsz>memory_size-offset))return EFBIG;
		destination=(uint8_t*)memory+(size_t)offset;
		if(program->p_filesz){
			file_end=(uint64_t)program->p_offset+program->p_filesz;
			if(!split){
				if(unlikely(file_end>fw->size))return EINVAL;
				memcpy(destination,fw->data+program->p_offset,program->p_filesz);
			}else{
				r=mdt_load_split(destination,program->p_filesz,index,firmware_name,dev,fw);
				if(r)return r;
			}
		}
		if(program->p_memsz>program->p_filesz)
			memzero(destination+program->p_filesz,program->p_memsz-program->p_filesz);
		mem_barrier();
		if(callback){
			r=callback(context,index,physical+offset,program->p_filesz,program->p_memsz);
			if(r)return r;
		}
	}
	mem_barrier();
	if(relocation_base)*relocation_base=relocation;
	return 0;
}

int qcom_mdt_load_no_init(
	device*dev,const firmware*fw,const char*firmware_name,void*memory,uint64_t physical,size_t memory_size,uint64_t*relocation_base
){
	return qcom_mdt_load_no_init_cb(
		dev,fw,firmware_name,memory,physical,memory_size,relocation_base,NULL,NULL
	);
}

static int mdt_pas_init(
	device*dev,const firmware*fw,const char*firmware_name,uint32_t pas_id,uint64_t physical,qcom_scm_pas_context*context
){
	mdt_image image;
	void*metadata=NULL;
	size_t metadata_size=0;
	uint64_t minimum;
	uint64_t maximum;
	bool relocatable;
	int r;
	if((r=mdt_validate(fw,&image))!=0){
		dev_error(dev,"%s: MDT header validation failed: %s",firmware_name,strerror(r));
		return r;
	}
	if((r=mdt_image_bounds(&image,&minimum,&maximum,&relocatable))!=0){
		dev_error(dev,"%s: MDT segment bounds failed: %s",firmware_name,strerror(r));
		return r;
	}
	if((r=qcom_mdt_read_metadata(dev,fw,firmware_name,&metadata,&metadata_size))!=0){
		dev_error(dev,"%s: MDT metadata parse failed: %s",firmware_name,strerror(r));
		return r;
	}
	r=qcom_scm_pas_init_image(pas_id,metadata,metadata_size,context);
	free(metadata);
	if(r){
		dev_error(dev,"%s: PAS_INIT_IMAGE id %u failed: %s",firmware_name,pas_id,strerror(r));
		return r;
	}
	if(relocatable){
		r=qcom_scm_pas_mem_setup(pas_id,physical,maximum-minimum);
		if(r){
			dev_error(dev,"%s: PAS_MEM_SETUP id %u failed: %s",firmware_name,pas_id,strerror(r));
			if(context)qcom_scm_pas_metadata_release(context);
			return r;
		}
	}
	return 0;
}

int qcom_mdt_load(
	device*dev,const firmware*fw,const char*firmware_name,uint32_t pas_id,void*memory,uint64_t physical,size_t memory_size,
	uint64_t*relocation_base
){
	int r;
	r=mdt_pas_init(dev,fw,firmware_name,pas_id,physical,NULL);
	if(r)return r;
	return qcom_mdt_load_no_init(dev,fw,firmware_name,memory,physical,memory_size,relocation_base);
}

int qcom_mdt_pas_load(
	qcom_scm_pas_context*context,const firmware*fw,const char*firmware_name,void*memory,uint64_t*relocation_base
){
	int r;
	if(unlikely(!context||!context->dev))return EINVAL;
	r=mdt_pas_init(context->dev,fw,firmware_name,context->pas_id,context->mem_phys,context);
	if(r)return r;
	return qcom_mdt_load_no_init(
		context->dev,fw,firmware_name,memory,context->mem_phys,context->mem_size,relocation_base
	);
}
