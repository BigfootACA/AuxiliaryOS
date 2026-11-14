/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "boot-info"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/boot-info.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/unusable.h>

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

enum acpi_option{
	ACPI_OPTION_AUTO,
	ACPI_OPTION_OFF,
	ACPI_OPTION_ON,
	ACPI_OPTION_FORCE,
};

static enum acpi_option acpi_option(void){
	const char*line=cmdline_get();
	size_t length=cmdline_get_length(),offset=0;
	enum acpi_option option=ACPI_OPTION_AUTO;
	while(offset<length){
		while(offset<length&&(line[offset]==' '||line[offset]=='\t'))offset++;
		size_t start=offset;
		while(offset<length&&line[offset]!=' '&&line[offset]!='\t')offset++;
		size_t count=offset-start;
		if(same_token(line+start,count,"acpi=off"))option=ACPI_OPTION_OFF;
		else if(same_token(line+start,count,"acpi=on"))option=ACPI_OPTION_ON;
		else if(same_token(line+start,count,"acpi=force"))option=ACPI_OPTION_FORCE;
	}
	return option;
}

bool boot_info_acpi_forced(void){
	return acpi_option()==ACPI_OPTION_FORCE;
}

static int acpi_read(void*context,uint64_t address,void*buffer,size_t size){
	(void)context;
	if(!address||!size||size>1024U*1024U||address>UINT64_MAX-size)return EOVERFLOW;
	uintn_t mapping;
	/* a kexec handover's old system may still own the page */
	if(address<=UINTN_MAX-size&&mm_range_has_unusable(round_down((uintn_t)address,PAGE_SIZE),
		round_up((uintn_t)address+size,PAGE_SIZE)-round_down((uintn_t)address,PAGE_SIZE))){
		log_warn("ACPI table at 0x%"FMT_H64" lies in memory the old system keeps; not read",address);
		return EACCES;
	}
	/*
	 * Source selection runs before mm_init() and needs an early mapping.
	 * Later callers (self tests) must use the existing linear map instead:
	 * remapping RAM as firmware would make the direct map read-only.
	 */
	if(mm_phy_is_initialized())mapping=mm_phys_to_virt(address);
	else mapping=mm_map_kernel_phy_mem(
		address,size,MEM_FIRMWARE,
		(memory_map_flags){.num=MEM_FLAG_READABLE}
	);
	if(mapping==UINTN_MAX)return EFAULT;
	if(!mapping)return ENOMEM;
	memcpy(buffer,(void*)mapping,size);
	return 0;
}

static bool acpi_root_valid(uint64_t root,uint8_t revision){
	acpi_rsdp rsdp;
	if(!root||acpi_read(NULL,root,&rsdp,sizeof(rsdp)))return false;
	bool valid=!memcmp(rsdp.signature,"RSD PTR ",8);
	valid=valid&&!sum_bytes(&rsdp,offsetof(acpi_rsdp,length));
	valid=valid&&(!revision||rsdp.revision==revision);
	if(valid&&rsdp.revision>=2)
		valid=rsdp.length>=sizeof(rsdp)&&rsdp.length<=4096;
	return valid;
}

static int acpi_valid(uint64_t root,uint8_t revision){
	if(!acpi_root_valid(root,revision))return EINVAL;
	return acpi_source_walk(root,acpi_read,NULL,NULL);
}

bool boot_info_dt_is_hardware(int root){
	int node;
	if(root<0)return false;
	if(fdt_getprop(fdt_address,root,"auxiliaryos,transport-only",NULL))return false;
	fdt_for_each_subnode(node,fdt_address,root){
		const char*name=fdt_get_name(fdt_address,node,NULL);
		if(!name)continue;
		if(!strcmp(name,"chosen"))continue;
		if(!strcmp(name,"hypervisor")&&
			!fdt_node_check_compatible(fdt_address,node,"xen,xen"))continue;
		return true;
	}
	return false;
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

void boot_info_set_kiosk_policy(enum boot_kiosk_policy policy,bool verified){
	if(policy>BOOT_KIOSK_POLICY_KIOSK){
		boot_info.kiosk_policy=BOOT_KIOSK_POLICY_NONE;
		boot_info.kiosk_policy_verified=false;
		return;
	}
	boot_info.kiosk_policy=policy;
	boot_info.kiosk_policy_verified=verified;
}

int boot_info_select(void){
	int root=fdt_address?of_path_offset(fdt_address,"/"):-1;
	enum acpi_option option=acpi_option();
	bool hardware=root>=0&&boot_info_dt_is_hardware(root);
	int acpi_error=ENOENT;
	if(boot_info.dt_kind==BOOT_DT_TRANSPORT)
		hardware=false;
	else if(boot_info.dt_kind==BOOT_DT_HARDWARE)
		hardware=true;
	boot_info.acpi_error=0;
	boot_info.dt_kind=hardware?BOOT_DT_HARDWARE:(root>=0?BOOT_DT_TRANSPORT:BOOT_DT_NONE);
	if(option==ACPI_OPTION_OFF){
		if(!hardware){
			log_error("ACPI disabled but no hardware device tree is available");
			return ENOENT;
		}
		boot_info.source=BOOT_SOURCE_DT;
	}else if(option==ACPI_OPTION_AUTO&&hardware){
		boot_info.source=BOOT_SOURCE_DT;
	}else if(!(acpi_error=acpi_valid(boot_info.acpi_root,boot_info.acpi_revision))){
		boot_info.source=BOOT_SOURCE_ACPI;
	}else if(option==ACPI_OPTION_FORCE){
		boot_info.source=BOOT_SOURCE_ACPI;
		boot_info.acpi_error=acpi_error;
		log_error("ACPI is unusable at 0x%"FMT_H64": %s",boot_info.acpi_root,strerror(acpi_error));
	}else if(hardware){
		boot_info.source=BOOT_SOURCE_DT;
		log_warn("ACPI initialization failed; using the device tree: %s",strerror(acpi_error));
	}else{
		log_error("neither a hardware device tree nor a valid ACPI root is available: %s",strerror(acpi_error));
		return acpi_error;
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
