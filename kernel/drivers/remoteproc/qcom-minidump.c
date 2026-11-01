#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<elf.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include"qcom-minidump.h"

#define MINIDUMP_MAX_REGIONS 256U

static int dump_range(const qcom_dump_memory*memory,bool physical,uint64_t address,size_t size){
	uint64_t base;
	if(!memory||!memory->stopped||!memory->accessible)return EACCES;
	if(!memory->mapped)return ENXIO;
	base=physical?memory->physical:memory->device_address;
	if(!size||address<base||size>memory->size||address-base>memory->size-size)return ERANGE;
	return 0;
}

int qcom_dump_read_memory(
	const qcom_dump_memory*memory,bool physical,uint64_t address,void*out,size_t size
){
	uint64_t base;
	int result;
	if(!out)return EINVAL;
	if((result=dump_range(memory,physical,address,size)))return result;
	base=physical?memory->physical:memory->device_address;
	memcpy(out,(const uint8_t*)memory->mapped+(size_t)(address-base),size);
	return 0;
}

int qcom_register_dump_segments(
	remoteproc*rproc,const firmware*image,uint64_t device_address,size_t memory_size
){
	qcom_mdt_info info;
	Elf32_Ehdr header;
	int result;
	if(!rproc||!image||!memory_size)return EINVAL;
	if((result=qcom_mdt_get_info(image,&info)))return result;
	if(image->size<sizeof(header))return EBADMSG;
	memcpy(&header,image->data,sizeof(header));
	remoteproc_coredump_clear_segments(rproc);
	result=remoteproc_coredump_set_elf_info(rproc,ELFCLASS32,le16toh(header.e_machine),
		le32toh(header.e_entry),false);
	if(result)return result;
	for(unsigned index=0;index<le16toh(header.e_phnum);index++){
		Elf32_Phdr program;
		uint64_t address;
		size_t size;
		memcpy(&program,image->data+le32toh(header.e_phoff)+(size_t)index*sizeof(program),sizeof(program));
		if(le32toh(program.p_type)!=PT_LOAD||!le32toh(program.p_memsz)||
		   (le32toh(program.p_flags)&QCOM_MDT_TYPE_MASK)==QCOM_MDT_TYPE_HASH)continue;
		address=le32toh(program.p_paddr),size=le32toh(program.p_memsz);
		if(address<device_address||size>memory_size||address-device_address>memory_size-size){
			result=ERANGE;
			goto fail;
		}
		if((result=remoteproc_coredump_add_segment(rproc,address,size)))goto fail;
	}
	return 0;
fail:
	remoteproc_coredump_clear_segments(rproc);
	return result;
}

static int minidump_read(
	remoteproc*rproc,uint64_t address,size_t offset,void*out,size_t size,void*private
){
	(void)rproc;
	if(address>UINT64_MAX-offset)return EOVERFLOW;
	return qcom_dump_read_memory(private,true,address+offset,out,size);
}

int qcom_minidump_capture(
	remoteproc*rproc,unsigned subsystem_id,const void*toc,size_t toc_size,
	const qcom_dump_memory*memory
){
	qcom_minidump_subsystem subsystem;
	qcom_minidump_region*regions=NULL;
	remoteproc_dump_segment*full_segments;
	uint32_t status,count;
	uint64_t address;
	size_t offset=offsetof(qcom_minidump_toc,subsystems),table_size;
	bool sections;
	int result;
	if(!rproc||!memory)return EINVAL;
	if(!memory->stopped||!memory->accessible)return EACCES;
	if(!toc)return ENOENT;
	if(toc_size<offset)return EMSGSIZE;
	memcpy(&status,toc,sizeof(status));
	if(!le32toh(status))return ENOENT;
	if(subsystem_id>=(toc_size-offset)/sizeof(subsystem))return ERANGE;
	memcpy(&subsystem,(const uint8_t*)toc+offset+(size_t)subsystem_id*sizeof(subsystem),sizeof(subsystem));
	address=le64toh(subsystem.regions_base);
	if(le32toh(subsystem.status)!=1||le32toh(subsystem.enabled)!=QCOM_MINIDUMP_ENABLED||!address)
		return remoteproc_coredump_capture(rproc);
	if(le32toh(subsystem.encryption_status)!=QCOM_MINIDUMP_ENCRYPTION_DONE)return EAGAIN;
	count=le32toh(subsystem.region_count);
	if(!count)return ENODATA;
	if(count>MINIDUMP_MAX_REGIONS)return EFBIG;
	table_size=(size_t)count*sizeof(*regions);
	if((result=dump_range(memory,true,address,table_size)))return result;
	if(!(regions=malloc(table_size)))return ENOMEM;
	if((result=qcom_dump_read_memory(memory,true,address,regions,table_size)))goto out;
	full_segments=rproc->dump_segments,sections=rproc->dump_sections;
	rproc->dump_segments=NULL,rproc->dump_sections=true;
	for(unsigned index=0;index<count;index++){
		qcom_minidump_region*region=&regions[index];
		char name[sizeof(region->name)];
		uint64_t size=le64toh(region->size);
		if(le32toh(region->valid)!=QCOM_MINIDUMP_REGION_VALID)continue;
		address=le64toh(region->address);
		if(size>SIZE_MAX){result=EOVERFLOW;goto restore;}
		if((result=dump_range(memory,true,address,(size_t)size)))goto restore;
		memcpy(name,region->name,sizeof(name)-1U),name[sizeof(name)-1U]=0;
		result=remoteproc_coredump_add_custom_segment(rproc,address,(size_t)size,
			name,minidump_read,(void*)memory);
		if(result)goto restore;
	}
	result=remoteproc_coredump_capture(rproc);
restore:
	remoteproc_coredump_clear_segments(rproc);
	rproc->dump_segments=full_segments,rproc->dump_sections=sections;
out:
	free(regions);
	return result;
}
