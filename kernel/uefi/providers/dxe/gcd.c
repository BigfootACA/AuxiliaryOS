/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"dxe-private.h"

typedef struct gcd_seed{
	efi_gcd_map*map;
	uintn_t owner;
	efi_status status;
}gcd_seed;

static int seed_descriptor(const efi_memory_descriptor*descriptor,size_t index,void*context){
	(void)index;
	gcd_seed*seed=context;
	if(descriptor->physical_start.uintn>=seed->map->limit)return 0;
	uint64_t base=descriptor->physical_start.uintn,length=descriptor->pages*PAGE_SIZE;
	if(!length||length>seed->map->limit-base){
		seed->status=EFI_UNSUPPORTED;
		return EINVAL;
	}
	unsigned type=efi_gcd_mem_sys_mem;
	if(descriptor->type==efi_reserved_memory_type||descriptor->type==efi_unusable_memory)type=efi_gcd_mem_reserved;
	else if(descriptor->type==efi_mmio||descriptor->type==efi_mmio_port_space)type=efi_gcd_mem_mmio;
	else if(descriptor->type==efi_persistent_memory)type=efi_gcd_mem_persist;
	uint64_t attributes=descriptor->attribute&(EFI_CACHE_ATTRIBUTE_MASK|EFI_MEMORY_ACCESS_MASK);
	/* RAM may be any of its cache capabilities but is mapped write-back. */
	uint64_t current=attributes;
	if(current&EFI_MEMORY_WB)current&=~(EFI_CACHE_ATTRIBUTE_MASK&~EFI_MEMORY_WB);
	efi_gcd_range range={
		.type=type,
		.capabilities=(attributes&EFI_CACHE_ATTRIBUTE_MASK)|EFI_MEMORY_ACCESS_MASK,
		.attributes=current,
		.image=seed->owner,
		.firmware=true,
	};
	seed->status=efi_gcd_map_change(seed->map,base,length,EFI_GCD_ADD,&range,NULL,NULL);
	return seed->status==EFI_SUCCESS?0:EIO;
}

static efi_status prepare(efi_dxe_state*state){
	if(state->maps_ready)return EFI_SUCCESS;
	efi_gcd_map memory={0},io={0};
	efi_status status=efi_gcd_map_create(&memory,UINT64_C(1)<<PHY_ADDR_BITS,false);
	if(status==EFI_SUCCESS)status=efi_gcd_map_create(&io,UINT64_C(1)<<16,true);
	if(status==EFI_SUCCESS){
		efi_memory_descriptor*descriptors=malloc(EFI_GCD_RANGE_LIMIT*sizeof(*descriptors));
		if(!descriptors)status=EFI_OUT_OF_RESOURCES;
		else{
			size_t count=EFI_GCD_RANGE_LIMIT;
			uintn_t key=0;
			status=efi_domain_get_memory_map(state->domain,descriptors,&count,&key);
			gcd_seed seed={&memory,state->core->metadata,EFI_SUCCESS};
			if(status==EFI_SUCCESS)for(size_t i=0;i<count;i++)if(seed_descriptor(descriptors+i,i,&seed))break;
			if(seed.status!=EFI_SUCCESS)status=seed.status;
			free(descriptors);
		}
	}
	if(status==EFI_SUCCESS){
		state->memory=memory;
		state->io=io;
		state->maps_ready=true;
	}else{
		efi_gcd_map_free(&memory);
		efi_gcd_map_free(&io);
	}
	return status;
}

static efi_status apply_attributes(void*context,uint64_t base,uint64_t length,uint64_t attributes){
	efi_dxe_state*state=context;
	uint64_t cache=attributes&EFI_CACHE_ATTRIBUTE_MASK;
	if(attributes&~(EFI_CACHE_ATTRIBUTE_MASK|EFI_MEMORY_ACCESS_MASK))return EFI_UNSUPPORTED;
	if(cache!=EFI_MEMORY_UC&&cache!=EFI_MEMORY_WC&&cache!=EFI_MEMORY_WT&&cache!=EFI_MEMORY_WB)return EFI_UNSUPPORTED;
	efi_status status=efi_domain_set_memory_cache(state->domain,base,length,cache);
	if(status!=EFI_SUCCESS)return status;
	return efi_domain_update_memory_attributes(state->domain,base,length,attributes&EFI_MEMORY_ACCESS_MASK,EFI_MEMORY_ATTRIBUTE_REPLACE);
}

static bool output(efi_domain*domain,uint64_t address,size_t size){
	return address<=UINTN_MAX&&efi_provider_user_range(domain->mm,address,size,VM_WRITE);
}

static efi_gcd_mem_space_desc memory_descriptor(const efi_gcd_range*range){
	return (efi_gcd_mem_space_desc){range->base,range->length,range->capabilities,range->attributes,
		(efi_gcd_mem_type)range->type,(void*)range->image,(void*)range->device};
}

static efi_gcd_io_space_desc io_descriptor(const efi_gcd_range*range){
	return (efi_gcd_io_space_desc){range->base,range->length,(efi_gcd_io_type)range->type,(void*)range->image,(void*)range->device};
}

static efi_status get_descriptor(efi_dxe_state*state,efi_gcd_map*map,const uint64_t*args){
	size_t size=map->io?sizeof(efi_gcd_io_space_desc):sizeof(efi_gcd_mem_space_desc);
	if(!output(state->domain,args[1],size))return EFI_INVALID_PARAMETER;
	const efi_gcd_range*range=efi_gcd_map_find(map,args[0]);
	if(!range)return EFI_NOT_FOUND;
	if(map->io){
		efi_gcd_io_space_desc descriptor=io_descriptor(range);
		return mm_copy_to_user(state->domain->mm,args[1],&descriptor,sizeof(descriptor))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	efi_gcd_mem_space_desc descriptor=memory_descriptor(range);
	return mm_copy_to_user(state->domain->mm,args[1],&descriptor,sizeof(descriptor))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status get_map(efi_dxe_state*state,efi_gcd_map*map,const uint64_t*args){
	efi_domain*domain=state->domain;
	if(!output(domain,args[0],sizeof(uintn_t))||!output(domain,args[1],sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	size_t stride=map->io?sizeof(efi_gcd_io_space_desc):sizeof(efi_gcd_mem_space_desc);
	uintn_t buffer=0,count=map->count;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,map->count*stride,&buffer);
	if(status!=EFI_SUCCESS)return status;
	for(size_t i=0;i<map->count;i++){
		if(map->io){
			efi_gcd_io_space_desc descriptor=io_descriptor(map->ranges+i);
			if(mm_copy_to_user(domain->mm,buffer+i*stride,&descriptor,sizeof(descriptor)))goto invalid;
		}else{
			efi_gcd_mem_space_desc descriptor=memory_descriptor(map->ranges+i);
			if(mm_copy_to_user(domain->mm,buffer+i*stride,&descriptor,sizeof(descriptor)))goto invalid;
		}
	}
	if(mm_copy_to_user(domain->mm,args[0],&count,sizeof(count))||mm_copy_to_user(domain->mm,args[1],&buffer,sizeof(buffer)))goto invalid;
	return EFI_SUCCESS;
invalid:
	(void)efi_domain_free_pool(domain,buffer);
	return EFI_INVALID_PARAMETER;
}

efi_status efi_dxe_gcd(efi_dxe_state*state,efi_dxe_method method,const uint64_t*args){
	efi_status status=prepare(state);
	if(status!=EFI_SUCCESS)return status;
	bool io=method>=EFI_DXE_ADD_IO&&method<=EFI_DXE_GET_IO_MAP;
	efi_gcd_map*map=io?&state->io:&state->memory;
	if(method==EFI_DXE_GET_MEMORY_DESCRIPTOR||method==EFI_DXE_GET_IO_DESCRIPTOR)return get_descriptor(state,map,args);
	if(method==EFI_DXE_GET_MEMORY_MAP||method==EFI_DXE_GET_IO_MAP)return get_map(state,map,args);
	if(method==EFI_DXE_ALLOCATE_MEMORY||method==EFI_DXE_ALLOCATE_IO){
		if(args[0]>=efi_gcd_alloc_max||args[1]>=(unsigned)(io?efi_gcd_io_max:efi_gcd_mem_max)||args[2]>=64||
			!output(state->domain,args[4],sizeof(uint64_t))||!efi_protocol_handle_valid(state->domain,args[5])||
			(args[6]&&!efi_protocol_handle_valid(state->domain,args[6])))return EFI_INVALID_PARAMETER;
		uint64_t address=0;
		efi_image_record*owner=efi_image_find_get(state->domain,args[5]);
		if(!owner)return EFI_INVALID_PARAMETER;
		efi_image_unref(owner);
		if(mm_copy_from_user(state->domain->mm,&address,args[4],sizeof(address)))return EFI_INVALID_PARAMETER;
		status=efi_gcd_map_allocate(map,args[0],args[1],args[2],args[3],&address,args[5],args[6]);
		if(status==EFI_SUCCESS&&mm_copy_to_user(state->domain->mm,args[4],&address,sizeof(address))){
			efi_gcd_range unused={0};
			(void)efi_gcd_map_change(map,address,args[3],EFI_GCD_FREE,&unused,NULL,NULL);
			return EFI_INVALID_PARAMETER;
		}
		return status;
	}
	efi_gcd_range value={0};
	efi_gcd_change change;
	uint64_t base=args[0],length=args[1];
	switch(method){
		case EFI_DXE_ADD_MEMORY:case EFI_DXE_ADD_IO:
			if(!args[0]||args[0]>=(unsigned)(io?efi_gcd_io_max:efi_gcd_mem_max))return EFI_INVALID_PARAMETER;
			value.type=args[0];
			value.capabilities=io?0:args[3];
			base=args[1];
			length=args[2];
			change=EFI_GCD_ADD;
			break;
		case EFI_DXE_FREE_MEMORY:case EFI_DXE_FREE_IO:change=EFI_GCD_FREE;break;
		case EFI_DXE_REMOVE_MEMORY:case EFI_DXE_REMOVE_IO:change=EFI_GCD_REMOVE;break;
		case EFI_DXE_SET_MEMORY_ATTRIBUTES:change=EFI_GCD_ATTRIBUTES;value.attributes=args[2];break;
		case EFI_DXE_SET_MEMORY_CAPABILITIES:change=EFI_GCD_CAPABILITIES;value.capabilities=args[2];break;
		default:return EFI_UNSUPPORTED;
	}
	status=efi_gcd_map_change(map,base,length,change,&value,apply_attributes,state);
	/* New memory attributes are in force before the caller runs again. */
	if(status==EFI_SUCCESS&&method==EFI_DXE_SET_MEMORY_ATTRIBUTES)status=efi_domain_apply_translation(state->domain);
	return status;
}

static efi_status gcd_invoke(const efi_dxe_service*service,efi_dxe_state*state,const uint64_t*args){
	return efi_dxe_gcd(state,(efi_dxe_method)service->method,args);
}

REGISTER_EFI_DXE_SERVICE(add_memory,ADD_MEMORY,4,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(allocate_memory,ALLOCATE_MEMORY,7,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(free_memory,FREE_MEMORY,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(remove_memory,REMOVE_MEMORY,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(get_memory_descriptor,GET_MEMORY_DESCRIPTOR,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(set_memory_attributes,SET_MEMORY_ATTRIBUTES,3,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(get_memory_map,GET_MEMORY_MAP,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(set_memory_capabilities,SET_MEMORY_CAPABILITIES,3,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(add_io,ADD_IO,3,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(allocate_io,ALLOCATE_IO,7,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(free_io,FREE_IO,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(remove_io,REMOVE_IO,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(get_io_descriptor,GET_IO_DESCRIPTOR,2,true,gcd_invoke,NULL);
REGISTER_EFI_DXE_SERVICE(get_io_map,GET_IO_MAP,2,true,gcd_invoke,NULL);
