/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "boot-info"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/boot-info.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/memory.h>

struct boot_info boot_info={
	.size=sizeof(struct boot_info),
	.version=BOOT_INFO_VERSION,
};

static uint8_t sum_bytes(const void*buffer,size_t size){
	const uint8_t*bytes=buffer;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

static bool same_token(const char*token,size_t length,const char*want){
	size_t want_length=strlen(want);
	return length==want_length&&!memcmp(token,want,length);
}

static int acpi_option(void){
	const char*line=cmdline_get();
	size_t length=cmdline_get_length(),offset=0;
	int option=0;
	while(offset<length){
		while(offset<length&&(line[offset]==' '||line[offset]=='\t'))offset++;
		size_t start=offset;
		while(offset<length&&line[offset]!=' '&&line[offset]!='\t')offset++;
		size_t count=offset-start;
		if(same_token(line+start,count,"acpi=off"))option=-1;
		else if(same_token(line+start,count,"acpi=on")||same_token(line+start,count,"acpi=force"))option=1;
	}
	return option;
}

static bool acpi_root_valid(uint64_t root,uint8_t revision){
	if(!root)return false;
	acpi_rsdp rsdp;
	uintn_t mapping=mm_map_kernel_phy_mem(
		root,sizeof(rsdp),MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(!mapping)return false;
	memcpy(&rsdp,(void*)mapping,sizeof(rsdp));
	bool valid=!memcmp(rsdp.signature,"RSD PTR ",8);
	valid=valid&&!sum_bytes(&rsdp,offsetof(acpi_rsdp,length));
	valid=valid&&(!revision||rsdp.revision==revision);
	if(valid&&rsdp.revision>=2)
		valid=rsdp.length>=sizeof(rsdp)&&rsdp.length<=4096;
	return valid;
}

bool boot_info_dt_is_hardware(int root){
	int node;
	if(root<0)return false;
	fdt_for_each_subnode(node,fdt_address,root){
		const char*name=fdt_get_name(fdt_address,node,NULL);
		if(!name)continue;
		if(!strcmp(name,"cpus")||!strcmp(name,"soc")||!strcmp(name,"interrupt-controller")||
			!strcmp(name,"pci")||!strcmp(name,"pcie")||!strcmp(name,"memory@0"))
			return true;
	}
	return fdt_getprop(fdt_address,root,"compatible",NULL)!=NULL&&
		!fdt_getprop(fdt_address,root,"auxiliaryos,transport-only",NULL);
}

void boot_info_reset(void){
	uint32_t size=boot_info.size,version=boot_info.version;
	memzero(&boot_info,sizeof(boot_info));
	boot_info.size=size?:sizeof(boot_info);
	boot_info.version=version?:BOOT_INFO_VERSION;
}

void boot_info_set_dt(uint64_t address,uint64_t size,enum boot_dt_origin origin){
	boot_info.dt_address=address;
	boot_info.dt_size=size;
	boot_info.dt_origin=origin;
}

void boot_info_set_acpi(uint64_t root,uint8_t revision,enum boot_acpi_origin origin){
	boot_info.acpi_root=root;
	boot_info.acpi_revision=revision;
	boot_info.acpi_origin=origin;
}

void boot_info_set_efi(
	uint64_t system_table,uint64_t map,uint64_t map_size,uint64_t map_key,
	uint32_t descriptor_size,uint32_t descriptor_version
){
	boot_info.efi_system_table=system_table;
	boot_info.memory_map=map;
	boot_info.memory_map_size=map_size;
	boot_info.memory_map_key=map_key;
	boot_info.memory_descriptor_size=descriptor_size;
	boot_info.memory_descriptor_version=descriptor_version;
}

void boot_info_set_initrd(uint64_t start,uint64_t end){
	boot_info.initrd_start=start;
	boot_info.initrd_end=end;
}

int boot_info_select(void){
	int root=fdt_path_offset(fdt_address,"/");
	int option=acpi_option();
	bool hardware=root>=0&&boot_info_dt_is_hardware(root);
	bool acpi=false;
	if(boot_info.dt_kind==BOOT_DT_TRANSPORT)
		hardware=false;
	else if(boot_info.dt_kind==BOOT_DT_HARDWARE)
		hardware=true;
	if(boot_info.acpi_root)
		acpi=acpi_root_valid(boot_info.acpi_root,boot_info.acpi_revision);
	boot_info.dt_kind=hardware?BOOT_DT_HARDWARE:(root>=0?BOOT_DT_TRANSPORT:BOOT_DT_NONE);
	if(option>0){
		if(!acpi){
			log_error("ACPI requested but no valid root was supplied");
			return EINVAL;
		}
		boot_info.source=BOOT_SOURCE_ACPI;
	}else if(option<0){
		if(!hardware){
			log_error("ACPI disabled but no hardware device tree is available");
			return ENOENT;
		}
		boot_info.source=BOOT_SOURCE_DT;
	}else if(hardware){
		boot_info.source=BOOT_SOURCE_DT;
	}else if(acpi){
		boot_info.source=BOOT_SOURCE_ACPI;
	}else{
		log_error("neither a hardware device tree nor a valid ACPI root is available");
		return ENOENT;
	}
	if(boot_info.source==BOOT_SOURCE_ACPI)
		boot_info.dt_kind=BOOT_DT_TRANSPORT;
	log_info(
		"firmware source: %s%s",
		boot_info.source==BOOT_SOURCE_ACPI?"ACPI":"device tree",
		boot_info.source==BOOT_SOURCE_ACPI?"":" (transport tree)"
	);
	return 0;
}

void boot_info_publish(void){
	if(boot_info.dt_address&&!boot_info.dt_size)
		boot_info.dt_size=fdt_totalsize(fdt_address);
	boot_info.cmdline_address=(uint64_t)(uintptr_t)cmdline_get();
	boot_info.cmdline_length=cmdline_get_length();
}
