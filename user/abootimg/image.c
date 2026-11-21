/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"abootimg-image.h"
#include"../atomic-write.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define ABOOTIMG_OFF_KERNEL_SIZE 8U
#define ABOOTIMG_OFF_KERNEL_ADDRESS 12U
#define ABOOTIMG_OFF_RAMDISK_SIZE 16U
#define ABOOTIMG_OFF_RAMDISK_ADDRESS 20U
#define ABOOTIMG_OFF_SECOND_SIZE 24U
#define ABOOTIMG_OFF_SECOND_ADDRESS 28U
#define ABOOTIMG_OFF_TAGS_ADDRESS 32U
#define ABOOTIMG_OFF_PAGE_SIZE 36U
#define ABOOTIMG_OFF_VERSION 40U
#define ABOOTIMG_OFF_OS_VERSION 44U
#define ABOOTIMG_OFF_NAME 48U
#define ABOOTIMG_OFF_CMDLINE 64U
#define ABOOTIMG_OFF_ID 576U
#define ABOOTIMG_OFF_EXTRA_CMDLINE 608U
#define ABOOTIMG_OFF_DTBO_SIZE 1632U
#define ABOOTIMG_OFF_DTBO_OFFSET 1636U
#define ABOOTIMG_OFF_HEADER_SIZE 1644U
#define ABOOTIMG_OFF_DTB_SIZE 1648U
#define ABOOTIMG_OFF_DTB_ADDRESS 1652U

static uint32_t read_le32(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|
		((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}

static uint64_t read_le64(const uint8_t*data){
	return (uint64_t)read_le32(data)|((uint64_t)read_le32(data+4)<<32);
}

static void write_le32(uint8_t*data,uint32_t value){
	data[0]=(uint8_t)value,data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16),data[3]=(uint8_t)(value>>24);
}

static void write_le64(uint8_t*data,uint64_t value){
	write_le32(data,(uint32_t)value),write_le32(data+4,(uint32_t)(value>>32));
}

static bool add_size(size_t*value,size_t add){
	if(add>SIZE_MAX-*value)return false;
	*value+=add;
	return true;
}

static bool align_size(size_t*value,uint32_t page_size){
	if(!page_size||(page_size&(page_size-1U)))return false;
	size_t mask=page_size-1U;
	if(*value>SIZE_MAX-mask)return false;
	*value=(*value+mask)&~mask;
	return true;
}

static void set_error(char*error,size_t length,const char*format,const char*arg){
	if(!error||!length)return;
	if(arg)snprintf(error,length,format,arg);
	else snprintf(error,length,"%s",format);
}

uint32_t abootimg_header_size(uint32_t version){
	switch(version){
		case 1:return ABOOTIMG_V1_HEADER_SIZE;
		case 2:return ABOOTIMG_V2_HEADER_SIZE;
		default:return ABOOTIMG_BASE_HEADER_SIZE;
	}
}

bool abootimg_page_size_valid(uint32_t page_size){
	if(page_size<ABOOTIMG_PAGE_MIN||page_size>ABOOTIMG_PAGE_MAX)return false;
	return !(page_size&(page_size-1U));
}

void abootimg_section_clear(abootimg_section*section){
	if(!section)return;
	free(section->data);
	memset(section,0,sizeof(*section));
}

void abootimg_image_init(abootimg_image*image){
	if(!image)return;
	memset(image,0,sizeof(*image));
	image->page_size=ABOOTIMG_PAGE_MIN;
	image->header_version=0;
	strlcpy(image->name,"",sizeof(image->name));
}

void abootimg_image_free(abootimg_image*image){
	if(!image)return;
	abootimg_section_clear(&image->kernel);
	abootimg_section_clear(&image->ramdisk);
	abootimg_section_clear(&image->second);
	abootimg_section_clear(&image->recovery_dtbo);
	abootimg_section_clear(&image->dtb);
}

static int abootimg_section_load_limit(
	abootimg_section*section,const char*path,size_t limit,char*error,size_t length
){
	FILE*file;
	struct stat status;
	off_t size=-1;
	uint8_t*data=NULL;
	if(!section||!path||!path[0]){
		set_error(error,length,"No section path",NULL);
		errno=EINVAL;
		return -1;
	}
	if(!(file=fopen(path,"rb"))){
		set_error(error,length,"Cannot open section: %s",strerror(errno));
		return -1;
	}
	if(fseek(file,0,SEEK_END)<0||fstat(fileno(file),&status)<0||
	   (size=status.st_size)<0||(uint64_t)size>limit||
	   fseek(file,0,SEEK_SET)<0){
		set_error(error,length,"Cannot size section: %s",strerror(errno));
		fclose(file);
		if(size>=0&&(uint64_t)size>limit)errno=EFBIG;
		return -1;
	}
	if(size>0&&!(data=malloc((size_t)size))){
		set_error(error,length,"Not enough memory for section",NULL);
		fclose(file),errno=ENOMEM;
		return -1;
	}
	if(size>0&&fread(data,1,(size_t)size,file)!=(size_t)size){
		set_error(error,length,"Cannot read section: %s",strerror(errno));
		free(data),fclose(file),errno=EIO;
		return -1;
	}
	fclose(file);
	abootimg_section_clear(section);
	section->data=data,section->size=size>0?(size_t)size:0;
	return 0;
}

int abootimg_section_load(
	abootimg_section*section,const char*path,char*error,size_t length
){
	return abootimg_section_load_limit(section,path,ABOOTIMG_SECTION_MAX,error,length);
}

static int section_file_size(const char*path,size_t*size,char*error,size_t length){
	struct stat status;
	int saved;
	if(stat(path,&status)<0){
		saved=errno;
		set_error(error,length,"Cannot size section: %s",strerror(saved));
		errno=saved;
		return -1;
	}
	if(!S_ISREG(status.st_mode)||status.st_size<0){
		errno=EINVAL;
		set_error(error,length,"Cannot size section",NULL);
		return -1;
	}
	if((uint64_t)status.st_size>ABOOTIMG_SECTION_MAX){
		errno=EFBIG;
		set_error(error,length,"Section exceeds the size limit",NULL);
		return -1;
	}
	*size=(size_t)status.st_size;
	return 0;
}

static bool image_budget(const abootimg_image*image,size_t*remaining);

int abootimg_image_update_sections(
	abootimg_image*image,const char*kernel,const char*initrd,const char*second,
	const char*dtbo,const char*dtb,char*error,size_t length
){
	const char*paths[]={kernel,initrd,second,dtbo,dtb};
	abootimg_section staged[5]={0};
	abootimg_section*sections[5];
	size_t planned[5]={0},planned_total=0;
	size_t remaining=ABOOTIMG_FILE_MAX-6U*ABOOTIMG_PAGE_MAX;
	size_t live=ABOOTIMG_MEMORY_MAX;
	if(!image){errno=EINVAL;set_error(error,length,"No image",NULL);return -1;}
	sections[0]=&image->kernel,sections[1]=&image->ramdisk;
	sections[2]=&image->second,sections[3]=&image->recovery_dtbo;
	sections[4]=&image->dtb;
	if((!kernel||!kernel[0])&&!image->kernel.size){
		errno=EINVAL;
		set_error(error,length,"Enter a kernel path",NULL);
		return -1;
	}
	if(!image_budget(image,&live)){
		errno=EFBIG;
		set_error(error,length,"Boot image sections exceed the memory limit",NULL);
		return -1;
	}
	for(size_t index=0;index<5;index++){
		if(paths[index]&&paths[index][0])continue;
		if(sections[index]->size>remaining){
			errno=EFBIG;
			set_error(error,length,"Boot image sections are too large",NULL);
			return -1;
		}
		remaining-=sections[index]->size;
	}
	for(size_t index=0;index<5;index++){
		if(!paths[index]||!paths[index][0])continue;
		if(section_file_size(paths[index],&planned[index],error,length)<0)
			goto failed;
		if(planned[index]>remaining||planned[index]>live||
		   !add_size(&planned_total,planned[index])){
			errno=EFBIG;
			set_error(error,length,"Boot image sections are too large",NULL);
			goto failed;
		}
	}
	if(planned_total>remaining||planned_total>live){
		errno=EFBIG;
		set_error(error,length,"Boot image sections exceed the memory limit",NULL);
		goto failed;
	}
	for(size_t index=0;index<5;index++){
		if(!paths[index]||!paths[index][0])continue;
		if(abootimg_section_load_limit(&staged[index],paths[index],
			planned[index],error,length)<0)goto failed;
		remaining-=staged[index].size;
		live-=staged[index].size;
		if(index==0&&!staged[index].size){
			errno=EINVAL;
			set_error(error,length,"The kernel image is empty",NULL);
			goto failed;
		}
	}
	for(size_t index=0;index<5;index++){
		if(!paths[index]||!paths[index][0])continue;
		abootimg_section_clear(sections[index]);
		*sections[index]=staged[index];
	}
	return 0;
failed:
	{
		int saved=errno;
		for(size_t index=0;index<5;index++)
			abootimg_section_clear(&staged[index]);
		errno=saved;
		return -1;
	}
}

/* Keep prior sections alive until an update or load succeeds. */
static bool image_budget(const abootimg_image*image,size_t*remaining){
	const size_t sizes[]={image->kernel.size,image->ramdisk.size,
		image->second.size,image->recovery_dtbo.size,image->dtb.size};
	for(size_t i=0;i<5;i++){
		if(sizes[i]>ABOOTIMG_SECTION_MAX||sizes[i]>*remaining)return false;
		*remaining-=sizes[i];
	}
	return true;
}

static int load_image(
	const uint8_t*bytes,FILE*file,size_t size,abootimg_image*image,
	char*error,size_t length
){
	uint32_t version,page,header;
	size_t offset,starts[5],sizes[5]={0};
	size_t remaining=ABOOTIMG_MEMORY_MAX;
	uint64_t dtbo_offset=0;
	abootimg_image parsed;
	abootimg_section*sections[]={&parsed.kernel,&parsed.ramdisk,
		&parsed.second,&parsed.recovery_dtbo,&parsed.dtb};
	if(!bytes||!image||size<ABOOTIMG_BASE_HEADER_SIZE)goto truncated;
	if(size>ABOOTIMG_FILE_MAX)goto too_large;
	if(memcmp(bytes,"ANDROID!",8)){
		set_error(error,length,"Not an Android boot image",NULL);
		errno=EINVAL;
		return -1;
	}
	page=read_le32(bytes+ABOOTIMG_OFF_PAGE_SIZE);
	version=read_le32(bytes+ABOOTIMG_OFF_VERSION);
	if(!abootimg_page_size_valid(page)){
		set_error(error,length,"Invalid boot image page size",NULL);
		errno=EINVAL;
		return -1;
	}
	if(version>ABOOTIMG_VERSION_MAX){
		set_error(error,length,"Unsupported boot header version",NULL);
		errno=ENOTSUP;
		return -1;
	}
	header=abootimg_header_size(version);
	if(size<page||header>page||
	   (version&&read_le32(bytes+ABOOTIMG_OFF_HEADER_SIZE)!=header)){
		set_error(error,length,"Invalid boot header size",NULL);
		errno=EINVAL;
		return -1;
	}
	sizes[0]=read_le32(bytes+ABOOTIMG_OFF_KERNEL_SIZE);
	sizes[1]=read_le32(bytes+ABOOTIMG_OFF_RAMDISK_SIZE);
	sizes[2]=read_le32(bytes+ABOOTIMG_OFF_SECOND_SIZE);
	if(version>=1){
		sizes[3]=read_le32(bytes+ABOOTIMG_OFF_DTBO_SIZE);
		dtbo_offset=read_le64(bytes+ABOOTIMG_OFF_DTBO_OFFSET);
	}
	if(version>=2)sizes[4]=read_le32(bytes+ABOOTIMG_OFF_DTB_SIZE);

	if(!image_budget(image,&remaining))goto too_large;
	/* The buffer entry point retains its caller's whole input. */
	if(!file){
		if(size>remaining)goto too_large;
		remaining-=size;
	}
	offset=page;
	for(size_t i=0;i<5;i++){
		if(sizes[i]>ABOOTIMG_SECTION_MAX||sizes[i]>remaining)goto too_large;
		remaining-=sizes[i];
		if(i==3){
			if((!sizes[i]&&dtbo_offset)||(sizes[i]&&
			   (dtbo_offset<offset||dtbo_offset%page||dtbo_offset>size)))
				goto truncated;
			if(sizes[i])offset=(size_t)dtbo_offset;
		}
		starts[i]=offset;
		if(sizes[i]&&(offset>size||sizes[i]>size-offset))goto truncated;
		if(!add_size(&offset,sizes[i]))goto truncated;
		if(!align_size(&offset,page))goto truncated;
		if(offset>size)goto truncated;
	}
	abootimg_image_init(&parsed);
	parsed.header_version=version,parsed.page_size=page;
	parsed.kernel_address=read_le32(bytes+ABOOTIMG_OFF_KERNEL_ADDRESS);
	parsed.ramdisk_address=read_le32(bytes+ABOOTIMG_OFF_RAMDISK_ADDRESS);
	parsed.second_address=read_le32(bytes+ABOOTIMG_OFF_SECOND_ADDRESS);
	parsed.tags_address=read_le32(bytes+ABOOTIMG_OFF_TAGS_ADDRESS);
	parsed.os_version=read_le32(bytes+ABOOTIMG_OFF_OS_VERSION);
	parsed.recovery_dtbo_offset=dtbo_offset;
	memcpy(parsed.name,bytes+ABOOTIMG_OFF_NAME,ABOOTIMG_NAME_MAX);
	memcpy(parsed.cmdline,bytes+ABOOTIMG_OFF_CMDLINE,ABOOTIMG_CMDLINE_MAX);
	memcpy(parsed.id,bytes+ABOOTIMG_OFF_ID,ABOOTIMG_ID_MAX);
	memcpy(parsed.extra_cmdline,bytes+ABOOTIMG_OFF_EXTRA_CMDLINE,
		ABOOTIMG_EXTRA_CMDLINE_MAX);
	if(version>=2)parsed.dtb_address=read_le64(bytes+ABOOTIMG_OFF_DTB_ADDRESS);
	for(size_t i=0;i<5;i++){
		if(!sizes[i])continue;
		sections[i]->data=malloc(sizes[i]);
		if(!sections[i]->data){
			set_error(error,length,"Not enough memory for boot image",NULL);
			abootimg_image_free(&parsed),errno=ENOMEM;
			return -1;
		}
		sections[i]->size=sizes[i];
		if(!file)memcpy(sections[i]->data,bytes+starts[i],sizes[i]);
		else if(fseek(file,(long)starts[i],SEEK_SET)!=0||
			fread(sections[i]->data,1,sizes[i],file)!=sizes[i]){
			set_error(error,length,"Cannot read boot image section",NULL);
			abootimg_image_free(&parsed),errno=EIO;
			return -1;
		}
	}
	abootimg_image_free(image);
	*image=parsed;
	return 0;
truncated:
	set_error(error,length,"Invalid or truncated boot image layout",NULL);
	errno=EINVAL;
	return -1;
too_large:
	set_error(error,length,"Boot image exceeds the memory or size limit",NULL);
	errno=EFBIG;
	return -1;
}

int abootimg_image_load(
	const void*data,size_t size,abootimg_image*image,char*error,size_t length
){
	return load_image(data,NULL,size,image,error,length);
}

int abootimg_image_load_file(
	const char*path,abootimg_image*image,char*error,size_t length
){
	uint8_t header[ABOOTIMG_V2_HEADER_SIZE];
	struct stat status;
	FILE*file;
	int result=-1,saved;
	if(!path||!path[0]||!image){
		set_error(error,length,"No boot image path or destination",NULL);
		errno=EINVAL;
		return -1;
	}
	if(!(file=fopen(path,"rb"))){
		set_error(error,length,"Cannot open boot image: %s",strerror(errno));
		return -1;
	}
	if(fstat(fileno(file),&status)<0)goto done;
	if(!S_ISREG(status.st_mode)||status.st_size<(off_t)sizeof(header)){
		errno=EINVAL;
		goto done;
	}
	if(status.st_size>ABOOTIMG_FILE_MAX){
		errno=EFBIG;
		goto done;
	}
	if(fread(header,1,sizeof(header),file)!=sizeof(header)){
		errno=EIO;
		goto done;
	}
	result=load_image(header,file,(size_t)status.st_size,image,error,length);
done:
	saved=errno;
	if(result<0)set_error(error,length,"Cannot load boot image: %s",strerror(saved));
	fclose(file);
	errno=saved;
	return result;
}

static size_t bounded_string(const char*text,size_t maximum){
	return text?strnlen(text,maximum):0;
}

int abootimg_image_validate(
	const abootimg_image*image,char*error,size_t length
){
	if(!image){
		set_error(error,length,"No boot image",NULL);
		errno=EINVAL;
		return -1;
	}
	if(image->header_version>ABOOTIMG_VERSION_MAX){
		set_error(error,length,"Only boot header versions 0 to 2 are supported",NULL);
		errno=ENOTSUP;
		return -1;
	}
	if(!abootimg_page_size_valid(image->page_size)){
		set_error(error,length,"Page size must be a power of two from 2048 to 65536",
			NULL);
		errno=EINVAL;
		return -1;
	}
	if(!image->kernel.size){
		set_error(error,length,"A boot image needs a kernel",NULL);
		errno=EINVAL;
		return -1;
	}
	if(bounded_string(image->name,sizeof(image->name))>=sizeof(image->name)||
	   bounded_string(image->cmdline,sizeof(image->cmdline))>=sizeof(image->cmdline)||
	   bounded_string(image->extra_cmdline,sizeof(image->extra_cmdline))>=
	   sizeof(image->extra_cmdline)){
		set_error(error,length,"Name or command line is not terminated",NULL);
		errno=EINVAL;
		return -1;
	}
#if SIZE_MAX>UINT32_MAX
	if(image->kernel.size>UINT32_MAX||image->ramdisk.size>UINT32_MAX||
	   image->second.size>UINT32_MAX||image->recovery_dtbo.size>UINT32_MAX||
	   image->dtb.size>UINT32_MAX){
		set_error(error,length,"A boot image section is larger than 4 GiB",NULL);
		errno=EOVERFLOW;
		return -1;
	}
#endif
	if(image->header_version<1&&image->recovery_dtbo.size){
		set_error(error,length,"Recovery DTBO needs boot header version 1 or 2",NULL);
		errno=EINVAL;
		return -1;
	}
	if(image->header_version<2&&image->dtb.size){
		set_error(error,length,"DTB needs boot header version 2",NULL);
		errno=EINVAL;
		return -1;
	}
	return 0;
}

size_t abootimg_total_size(const abootimg_image*image){
	size_t offset;
	if(!image)return 0;
	offset=image->page_size;
	if(!add_size(&offset,image->kernel.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	if(!add_size(&offset,image->ramdisk.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	if(!add_size(&offset,image->second.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	if(image->header_version>=1&&image->recovery_dtbo.size){
		if(!add_size(&offset,image->recovery_dtbo.size))return 0;
		if(!align_size(&offset,image->page_size))return 0;
	}
	if(image->header_version>=2&&image->dtb.size){
		if(!add_size(&offset,image->dtb.size))return 0;
		if(!align_size(&offset,image->page_size))return 0;
	}
	return offset;
}

static size_t image_ramdisk_offset(const abootimg_image*image){
	size_t offset=image->page_size;
	if(!add_size(&offset,image->kernel.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	return offset;
}

static size_t image_second_offset(const abootimg_image*image){
	size_t offset=image_ramdisk_offset(image);
	if(!offset||!add_size(&offset,image->ramdisk.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	return offset;
}

static size_t image_dtbo_offset(const abootimg_image*image){
	size_t offset=image_second_offset(image);
	if(!offset||!add_size(&offset,image->second.size))return 0;
	if(!align_size(&offset,image->page_size))return 0;
	return offset;
}

int abootimg_image_build(
	const abootimg_image*image,void**data,size_t*size,char*error,size_t length
){
	uint8_t*bytes;
	size_t total,offset,remaining=ABOOTIMG_MEMORY_MAX;
	if(!data||!size){
		errno=EINVAL;
		return -1;
	}
	*data=NULL,*size=0;
	if(abootimg_image_validate(image,error,length)<0)return -1;
	total=abootimg_total_size(image);
	if(!total){
		set_error(error,length,"Boot image size overflows",NULL);
		errno=EOVERFLOW;
		return -1;
	}
	if(total>ABOOTIMG_FILE_MAX||!image_budget(image,&remaining)||total>remaining){
		set_error(error,length,"Boot image exceeds the memory or size limit",NULL);
		errno=EFBIG;
		return -1;
	}
	if(!(bytes=calloc(1,total))){
		set_error(error,length,"Not enough memory for boot image",NULL);
		errno=ENOMEM;
		return -1;
	}
	memcpy(bytes,"ANDROID!",8);
	write_le32(bytes+ABOOTIMG_OFF_KERNEL_SIZE,(uint32_t)image->kernel.size);
	write_le32(bytes+ABOOTIMG_OFF_KERNEL_ADDRESS,image->kernel_address);
	write_le32(bytes+ABOOTIMG_OFF_RAMDISK_SIZE,(uint32_t)image->ramdisk.size);
	write_le32(bytes+ABOOTIMG_OFF_RAMDISK_ADDRESS,image->ramdisk_address);
	write_le32(bytes+ABOOTIMG_OFF_SECOND_SIZE,(uint32_t)image->second.size);
	write_le32(bytes+ABOOTIMG_OFF_SECOND_ADDRESS,image->second_address);
	write_le32(bytes+ABOOTIMG_OFF_TAGS_ADDRESS,image->tags_address);
	write_le32(bytes+ABOOTIMG_OFF_PAGE_SIZE,image->page_size);
	write_le32(bytes+ABOOTIMG_OFF_VERSION,image->header_version);
	write_le32(bytes+ABOOTIMG_OFF_OS_VERSION,image->os_version);
	memcpy(bytes+ABOOTIMG_OFF_NAME,image->name,
		bounded_string(image->name,sizeof(image->name)));
	memcpy(bytes+ABOOTIMG_OFF_CMDLINE,image->cmdline,
		bounded_string(image->cmdline,sizeof(image->cmdline)));
	memcpy(bytes+ABOOTIMG_OFF_ID,image->id,sizeof(image->id));
	memcpy(bytes+ABOOTIMG_OFF_EXTRA_CMDLINE,image->extra_cmdline,
		bounded_string(image->extra_cmdline,sizeof(image->extra_cmdline)));
	if(image->header_version>=1){
		write_le32(bytes+ABOOTIMG_OFF_DTBO_SIZE,
			(uint32_t)image->recovery_dtbo.size);
		write_le64(bytes+ABOOTIMG_OFF_DTBO_OFFSET,
			image->recovery_dtbo.size?image_dtbo_offset(image):0);
		write_le32(bytes+ABOOTIMG_OFF_HEADER_SIZE,
			abootimg_header_size(image->header_version));
	}
	if(image->header_version>=2){
		write_le32(bytes+ABOOTIMG_OFF_DTB_SIZE,(uint32_t)image->dtb.size);
		write_le64(bytes+ABOOTIMG_OFF_DTB_ADDRESS,image->dtb_address);
	}
	offset=image->page_size;
	if(image->kernel.size)memcpy(bytes+offset,image->kernel.data,
		image->kernel.size);
	offset=image_ramdisk_offset(image);
	if(image->ramdisk.size)memcpy(bytes+offset,image->ramdisk.data,
		image->ramdisk.size);
	offset=image_second_offset(image);
	if(image->second.size)memcpy(bytes+offset,image->second.data,
		image->second.size);
	offset=image_dtbo_offset(image);
	if(image->recovery_dtbo.size)memcpy(bytes+offset,image->recovery_dtbo.data,
		image->recovery_dtbo.size);
	if(image->dtb.size){
		offset+=image->recovery_dtbo.size;
		if(!align_size(&offset,image->page_size)){
			free(bytes);
			set_error(error,length,"Boot image size overflows",NULL);
			errno=EOVERFLOW;
			return -1;
		}
		memcpy(bytes+offset,image->dtb.data,image->dtb.size);
	}
	*data=bytes,*size=total;
	return 0;
}

int abootimg_image_save_file(
	const char*path,const abootimg_image*image,char*error,size_t length
){
	void*data;
	size_t size;
	int result;
	if(!path||!path[0]){
		set_error(error,length,"No boot image path",NULL);
		errno=EINVAL;
		return -1;
	}
	if(abootimg_image_build(image,&data,&size,error,length)<0)return -1;
	result=user_atomic_write(path,data,size);
	if(result<0)set_error(error,length,"Cannot write boot image: %s",
		strerror(errno));
	free(data);
	return result;
}

int abootimg_image_extract(
	const abootimg_image*image,const char*kernel,const char*initrd,
	const char*second,const char*dtbo,const char*dtb,char*error,size_t length
){
	unsigned written=0;
	if(!image){
		set_error(error,length,"No boot image loaded",NULL);
		errno=EINVAL;
		return -1;
	}
	if(image->kernel.size&&kernel&&kernel[0]){
		if(user_atomic_write(kernel,image->kernel.data,image->kernel.size)<0)
			goto failed;
		written++;
	}
	if(image->ramdisk.size&&initrd&&initrd[0]){
		if(user_atomic_write(initrd,image->ramdisk.data,image->ramdisk.size)<0)
			goto failed;
		written++;
	}
	if(image->second.size&&second&&second[0]){
		if(user_atomic_write(second,image->second.data,image->second.size)<0)
			goto failed;
		written++;
	}
	if(image->recovery_dtbo.size&&dtbo&&dtbo[0]){
		if(user_atomic_write(dtbo,image->recovery_dtbo.data,
			image->recovery_dtbo.size)<0)goto failed;
		written++;
	}
	if(image->dtb.size&&dtb&&dtb[0]){
		if(user_atomic_write(dtb,image->dtb.data,image->dtb.size)<0)goto failed;
		written++;
	}
	if(!written){
		set_error(error,length,"No section path to write",NULL);
		errno=EINVAL;
		return -1;
	}
	return 0;
failed:
	set_error(error,length,"Cannot write section: %s",strerror(errno));
	return -1;
}

int abootimg_extract_path(
	const char*image,const char*name,char*path,size_t capacity
){
	const char*slash;
	size_t prefix,name_length;
	if(!image||!image[0]||!name||!name[0]||!path){errno=EINVAL;return -1;}
	slash=strrchr(image,'/');
	prefix=slash?(size_t)(slash-image)+1U:0;
	name_length=strlen(name);
	if(prefix>=capacity||name_length>=capacity-prefix){errno=ENAMETOOLONG;return -1;}
	memcpy(path,image,prefix);
	memcpy(path+prefix,name,name_length+1U);
	return 0;
}

void abootimg_summary(const abootimg_image*image,char*text,size_t length){
	if(!text||!length)return;
	if(!image){text[0]=0;return;}
	snprintf(text,length,"Header v%u  ·  page %u  ·  kernel %zu B  ·  ramdisk %zu B",
		image->header_version,image->page_size,image->kernel.size,
		image->ramdisk.size);
}
