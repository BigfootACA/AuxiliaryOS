/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../provider-private.h"
#include "../../execution/execution-private.h"
#include "reservations.h"
#include <efi/protocols/dt_fixup.h>
#include <efi/protocols/rng.h>
#include <kernel/core/fdt.h>
#include <kernel/core/sections.h>
#include <kernel/firmware/efi-protocol.h>
#include <kernel/firmware/efi-domain.h>
#include <libfdt.h>
#include <stdlib.h>
#include <string.h>

typedef struct dt_fixup_state{
	uintn_t backing;
	uintn_t stubs;
}dt_fixup_state;

extern const efi_guid gFdtTableGuid;

#define DT_FIXUP_SIZE_LIMIT (2U*1024U*1024U)
#define DT_FIXUP_MEMORY_LIMIT 256U
#define DT_FIXUP_EFI_MAP_LIMIT 4096U

static bool efi_ram_type(efi_memory_type type){
	switch(type){
		case efi_loader_code:case efi_loader_data:
		case efi_bs_code:case efi_bs_data:case efi_conventional_memory:
		case efi_rs_code:case efi_rs_data:
		case efi_acpi_reclaim_memory:case efi_acpi_memory_nvs:return true;
		default:return false;
	}
}

static void efi_map_entry(const efi_boot_mem_map*map,size_t index,efi_memory_descriptor*entry){
	memcpy(entry,(const uint8_t*)map->map+index*map->desc_size,sizeof(*entry));
}

static efi_status validate_efi_map(const efi_boot_mem_map*map){
	if(!map||!map->map||!map->map_size||map->desc_size<sizeof(efi_memory_descriptor)||
		map->map_size%map->desc_size||(uintn_t)map->map>UINTN_MAX-map->map_size)
		return EFI_DEVICE_ERROR;
	size_t count=map->map_size/map->desc_size;
	if(count>DT_FIXUP_EFI_MAP_LIMIT)return EFI_OUT_OF_RESOURCES;
	for(size_t index=0;index<count;index++){
		efi_memory_descriptor entry;
		efi_map_entry(map,index,&entry);
		if(!entry.pages)continue;
		uint64_t base=entry.physical_start.uintn;
		if(base%PAGE_SIZE||entry.pages>UINT64_MAX/PAGE_SIZE||
			base>UINT64_MAX-entry.pages*PAGE_SIZE)
			return EFI_DEVICE_ERROR;
		uint64_t end=base+entry.pages*PAGE_SIZE;
		for(size_t other=index+1;other<count;other++){
			efi_memory_descriptor candidate;
			efi_map_entry(map,other,&candidate);
			if(!candidate.pages)continue;
			uint64_t start=candidate.physical_start.uintn;
			if(candidate.pages>UINT64_MAX/PAGE_SIZE||start>UINT64_MAX-candidate.pages*PAGE_SIZE)
				return EFI_DEVICE_ERROR;
			if(base<start+candidate.pages*PAGE_SIZE&&start<end)return EFI_DEVICE_ERROR;
		}
	}
	return EFI_SUCCESS;
}

efi_status dt_fixup_memory(void*tree,void*host,const efi_boot_mem_map*map){
	int address_cells=fdt_address_cells(tree,0),size_cells=fdt_size_cells(tree,0);
	if(address_cells<1||address_cells>2||size_cells<1||size_cells>2)
		return EFI_INVALID_PARAMETER;
	if(map&&!map->map&&(map->map_size||map->desc_size))return EFI_DEVICE_ERROR;
	bool have_map=map&&map->map;
	if(!have_map&&!host)return EFI_UNSUPPORTED;
	if(have_map){
		efi_status valid=validate_efi_map(map);
		if(valid!=EFI_SUCCESS)return valid;
	}
	fdt32_t*reg=malloc(DT_FIXUP_MEMORY_LIMIT*4*sizeof(*reg));
	if(!reg)return EFI_OUT_OF_RESOURCES;
	size_t count=0,cells=0,index=0;
	uint64_t base,length;
	efi_status status=EFI_SUCCESS;
	for(;;){
		if(have_map){
			if(index==map->map_size/map->desc_size)break;
			efi_memory_descriptor entry;
			efi_map_entry(map,index++,&entry);
			if(!entry.pages||!efi_ram_type(entry.type))continue;
			base=entry.physical_start.uintn;
			length=entry.pages*PAGE_SIZE;
		}else if(!fdt_get_memory(host,(int)index++,&base,&length))break;
		if(count==DT_FIXUP_MEMORY_LIMIT){status=EFI_OUT_OF_RESOURCES;goto out;}
		if(!length||base>UINT64_MAX-length||
			(address_cells==1&&base>UINT32_MAX)||
			(size_cells==1&&length>UINT32_MAX)){
			status=EFI_UNSUPPORTED;
			goto out;
		}
		if(address_cells==2)reg[cells++]=cpu_to_fdt32(base>>32);
		reg[cells++]=cpu_to_fdt32(base);
		if(size_cells==2)reg[cells++]=cpu_to_fdt32(length>>32);
		reg[cells++]=cpu_to_fdt32(length);
		count++;
	}
	if(!count){status=EFI_UNSUPPORTED;goto out;}
	int primary=-1,node=fdt_first_subnode(tree,0);
	for(;node>=0;node=fdt_next_subnode(tree,node)){
		int length=0;
		const char*type=fdt_getprop(tree,node,"device_type",&length);
		const char*name=fdt_get_name(tree,node,NULL);
		if((!type||length!=sizeof("memory")||memcmp(type,"memory",sizeof("memory")))&&
			(!name||(strcmp(name,"memory")&&strncmp(name,"memory@",7))))continue;
		if(primary<0)primary=node;
		else if(fdt_setprop_string(tree,node,"status","disabled")){
			status=EFI_OUT_OF_RESOURCES;
			goto out;
		}
	}
	if(node!=-FDT_ERR_NOTFOUND){status=EFI_INVALID_PARAMETER;goto out;}
	if(primary<0)primary=fdt_add_subnode(tree,0,"memory");
	if(primary<0||fdt_setprop_string(tree,primary,"device_type","memory")||
		fdt_setprop_string(tree,primary,"status","okay")||
		fdt_setprop(tree,primary,"reg",reg,cells*sizeof(*reg)))
		status=EFI_OUT_OF_RESOURCES;
out:
	free(reg);
	return status;
}

static void destroy(efi_domain*domain,void*data){
	dt_fixup_state*state=data;
	if(!state)return;
	if(state->backing){
		efi_protocol_remove_handle(domain,state->backing);
		(void)efi_domain_free_owned(domain,state->backing,1);
	}
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static efi_status reserve_locked(efi_domain*domain,void*data){
	dt_reservations*reservations=data;
	return efi_domain_reserve_ranges_locked(domain,reservations->ranges,reservations->count);
}

static efi_status invoke_fixup(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	dt_fixup_state*state=data;
	uintn_t size;
	struct fdt_header header cdecl_attr(aligned(8));
	void*tree=NULL;
	dt_reservations reservations={0};
	efi_status status=EFI_SUCCESS;
	if(method||args[0]!=state->backing||!args[1]||!args[2]||
		args[1]>UINTN_MAX||args[2]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[2],sizeof(size),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&size,args[2],sizeof(size))||size<sizeof(header)||
		size>SIZE_MAX)return EFI_INVALID_PARAMETER;
	if(!args[3]||
		args[3]&~(uint64_t)(EFI_DT_APPLY_FIXUPS|EFI_DT_RESERVE_MEMORY|EFI_DT_INSTALL_TABLE))
		return EFI_INVALID_PARAMETER;
	uint32_t access=VM_READ;
	if(args[3]&EFI_DT_APPLY_FIXUPS)access|=VM_WRITE;
	if(!efi_provider_user_range(domain->mm,args[1],size,access))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&header,args[1],sizeof(header))||fdt_check_header(&header))
		return EFI_INVALID_PARAMETER;
	uint32_t total=fdt32_to_cpu(header.totalsize);
	if(total<sizeof(header)||total>DT_FIXUP_SIZE_LIMIT)return EFI_INVALID_PARAMETER;
	if(total>size){
		if(!(args[3]&EFI_DT_APPLY_FIXUPS))return EFI_INVALID_PARAMETER;
		size=total;
		return mm_copy_to_user(domain->mm,args[2],&size,sizeof(size))?
			EFI_INVALID_PARAMETER:EFI_BUFFER_TOO_SMALL;
	}
	tree=malloc((args[3]&EFI_DT_APPLY_FIXUPS)?DT_FIXUP_SIZE_LIMIT:total);
	if(!tree)return EFI_OUT_OF_RESOURCES;
	if(mm_copy_from_user(domain->mm,tree,args[1],total)||fdt_check_full(tree,total)){
		status=EFI_INVALID_PARAMETER;
		goto out;
	}
	if(args[3]&EFI_DT_APPLY_FIXUPS){
		if(fdt_open_into(tree,tree,DT_FIXUP_SIZE_LIMIT)){
			status=EFI_INVALID_PARAMETER;
			goto out;
		}
		status=dt_fixup_memory(tree,fdt_address,&efi_rt.map);
		if(status!=EFI_SUCCESS)goto out;
		int chosen=fdt_path_offset(tree,"/chosen");
		if(chosen==-FDT_ERR_NOTFOUND)chosen=fdt_add_subnode(tree,0,"chosen");
		if(chosen<0){status=EFI_OUT_OF_RESOURCES;goto out;}
		const efi_guid rng_guid=EFI_RNG_PROTOCOL_GUID;
		uintn_t rng_handle=0;
		if(efi_protocol_first(domain,&rng_guid,&rng_handle)==EFI_SUCCESS){
			const char*properties[]={"rng-seed","kaslr-seed"};
			for(size_t index=0;index<ARRAY_SIZE(properties);index++){
				int error=fdt_delprop(tree,chosen,properties[index]);
				if(error&&error!=-FDT_ERR_NOTFOUND){status=EFI_INVALID_PARAMETER;goto out;}
			}
		}
		if(fdt_pack(tree)){status=EFI_INVALID_PARAMETER;goto out;}
		total=fdt_totalsize(tree);
		if(total>size){
			size=total;
			status=mm_copy_to_user(domain->mm,args[2],&size,sizeof(size))?
				EFI_INVALID_PARAMETER:EFI_BUFFER_TOO_SMALL;
			goto out;
		}
	}
	if(args[3]&EFI_DT_RESERVE_MEMORY){
		status=dt_fixup_collect(tree,&reservations);
		if(status!=EFI_SUCCESS)goto out;
	}
	if((args[3]&EFI_DT_APPLY_FIXUPS)&&mm_copy_to_user(domain->mm,args[1],tree,total))
		{status=EFI_INVALID_PARAMETER;goto out;}
	if(args[3]&EFI_DT_INSTALL_TABLE)
		status=efi_configuration_install_prepared(domain,&gFdtTableGuid,(uintn_t)args[1],
			(args[3]&EFI_DT_RESERVE_MEMORY)?reserve_locked:NULL,&reservations);
	else if(args[3]&EFI_DT_RESERVE_MEMORY)
		status=efi_domain_reserve_ranges(domain,reservations.ranges,reservations.count);
out:
	free(reservations.ranges);
	free(tree);
	return status;
}

static int create(efi_domain*domain,void**data){
	dt_fixup_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	*data=state;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_DT_FIXUP,1,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_dt_fixup_protocol protocol={.revision=EFI_DT_FIXUP_PROTOCOL_REVISION,.fixup=(void*)state->stubs};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){status=EFI_DEVICE_ERROR;goto fail;}
	efi_protocol_binding binding={gEfiDtFixupProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&state->backing,&binding,1,false,false,NULL,NULL);
	if(status==EFI_SUCCESS)return 0;
fail:
	destroy(domain,state);
	*data=NULL;
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){return method==0?4:0;}

static const efi_provider_ops dt_fixup_provider={
	.type=EFI_PROVIDER_DT_FIXUP,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke_fixup,
};

REGISTER_EFI_PROVIDER(dt_fixup_provider);
