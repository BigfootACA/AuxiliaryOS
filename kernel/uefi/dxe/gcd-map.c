/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gcd-private.h"

efi_status efi_gcd_map_create(efi_gcd_map*map,uint64_t limit,bool io){
	if(!map||!limit)return EFI_INVALID_PARAMETER;
	memzero(map,sizeof(*map));
	map->ranges=zalloc(sizeof(*map->ranges));
	if(!map->ranges)return EFI_OUT_OF_RESOURCES;
	map->ranges[0].length=limit;
	map->count=1;
	map->limit=limit;
	map->io=io;
	return EFI_SUCCESS;
}

void efi_gcd_map_free(efi_gcd_map*map){
	if(!map)return;
	free(map->ranges);
	memzero(map,sizeof(*map));
}

const efi_gcd_range*efi_gcd_map_find(const efi_gcd_map*map,uint64_t address){
	if(!map||address>=map->limit)return NULL;
	for(size_t i=0;i<map->count;i++){
		const efi_gcd_range*range=map->ranges+i;
		if(address>=range->base&&address-range->base<range->length)return range;
	}
	return NULL;
}

static bool same(const efi_gcd_range*a,const efi_gcd_range*b){
	return a->type==b->type&&a->capabilities==b->capabilities&&a->attributes==b->attributes&&
		a->image==b->image&&a->device==b->device&&a->firmware==b->firmware;
}

static void append(efi_gcd_range*ranges,size_t*count,const efi_gcd_range*range){
	if(!range->length)return;
	if(*count&&ranges[*count-1].base+ranges[*count-1].length==range->base&&same(ranges+*count-1,range))
		ranges[*count-1].length+=range->length;
	else ranges[(*count)++]=*range;
}

static efi_status validate(const efi_gcd_range*old,efi_gcd_change change,const efi_gcd_range*value){
	switch(change){
		case EFI_GCD_ADD:return old->type||old->image?EFI_ACCESS_DENIED:EFI_SUCCESS;
		case EFI_GCD_ALLOCATE:return old->image||old->type!=value->type?EFI_NOT_FOUND:EFI_SUCCESS;
		case EFI_GCD_FREE:
			if(old->firmware)return EFI_ACCESS_DENIED;
			return old->image?EFI_SUCCESS:EFI_NOT_FOUND;
		case EFI_GCD_REMOVE:
			if(old->image)return EFI_ACCESS_DENIED;
			return old->type?EFI_SUCCESS:EFI_NOT_FOUND;
		case EFI_GCD_ATTRIBUTES:
			return value->attributes&~old->capabilities?EFI_UNSUPPORTED:EFI_SUCCESS;
		case EFI_GCD_CAPABILITIES:
			return old->attributes&~value->capabilities?EFI_UNSUPPORTED:EFI_SUCCESS;
		default:return EFI_INVALID_PARAMETER;
	}
}

efi_status efi_gcd_map_change(
	efi_gcd_map*map,uint64_t base,uint64_t length,efi_gcd_change change,const efi_gcd_range*value,
	efi_gcd_apply_attributes apply,void*context
){
	if(!map||!length||!value||(unsigned)change>EFI_GCD_CAPABILITIES)return EFI_INVALID_PARAMETER;
	if(base>=map->limit||length>map->limit-base)return EFI_UNSUPPORTED;
	if(change==EFI_GCD_ADD&&(!value->type||value->type>=(unsigned)(map->io?efi_gcd_io_max:efi_gcd_mem_max)))return EFI_INVALID_PARAMETER;
	if(map->count>EFI_GCD_RANGE_LIMIT-2)return EFI_OUT_OF_RESOURCES;
	efi_gcd_range*next=malloc((map->count+2)*sizeof(*next));
	if(!next)return EFI_OUT_OF_RESOURCES;
	uint64_t end=base+length;
	size_t count=0;
	efi_status status=EFI_SUCCESS;
	bool attributes_changed=false;
	for(size_t i=0;i<map->count;i++){
		efi_gcd_range range=map->ranges[i];
		uint64_t last=range.base+range.length;
		if(last<=base||range.base>=end){
			append(next,&count,&range);
			continue;
		}
		if((status=validate(&range,change,value))!=EFI_SUCCESS)goto done;
		if(range.base<base){
			efi_gcd_range prefix=range;
			prefix.length=base-range.base;
			append(next,&count,&prefix);
			range.base=base;
		}
		range.length=MIN(last,end)-range.base;
		switch(change){
			case EFI_GCD_ADD:
				range.type=value->type;
				range.capabilities=value->capabilities;
				range.attributes=value->attributes;
				range.image=value->image;
				range.device=value->device;
				range.firmware=value->firmware;
				break;
			case EFI_GCD_ALLOCATE:range.image=value->image;range.device=value->device;break;
			case EFI_GCD_FREE:range.image=range.device=0;break;
			case EFI_GCD_REMOVE:
				range.type=0;
				range.capabilities=range.attributes=0;
				break;
			case EFI_GCD_ATTRIBUTES:
				if(range.attributes!=value->attributes)attributes_changed=true;
				range.attributes=value->attributes;
				break;
			case EFI_GCD_CAPABILITIES:range.capabilities=value->capabilities;break;
		}
		append(next,&count,&range);
		if(last>end){
			range=map->ranges[i];
			range.base=end;
			range.length=last-end;
			append(next,&count,&range);
		}
	}
	if(change==EFI_GCD_ATTRIBUTES&&attributes_changed){
		if(!apply){
			status=EFI_NOT_AVAILABLE_YET;
			goto done;
		}
		status=apply(context,base,length,value->attributes);
		if(status!=EFI_SUCCESS)goto done;
	}
	free(map->ranges);
	map->ranges=next;
	map->count=count;
	next=NULL;
done:
	free(next);
	return status;
}

efi_status efi_gcd_map_allocate(
	efi_gcd_map*map,efi_gcd_alloc_type allocation,unsigned type,unsigned alignment,uint64_t length,
	uint64_t*address,uintn_t image,uintn_t device
){
	if(!map||!address||!length||!image||!type||(unsigned)allocation>=efi_gcd_alloc_max||alignment>=64||
		type>=(unsigned)(map->io?efi_gcd_io_max:efi_gcd_mem_max))return EFI_INVALID_PARAMETER;
	bool top=allocation==efi_gcd_alloc_any_search_top_down||allocation==efi_gcd_alloc_max_addr_search_top_down;
	uint64_t limit=map->limit,mask=(UINT64_C(1)<<alignment)-1;
	if(allocation==efi_gcd_alloc_max_addr_search_bottom_up||allocation==efi_gcd_alloc_max_addr_search_top_down)
		if(*address<limit-1)limit=*address+1;
	for(size_t cursor=0;cursor<map->count;cursor++){
		const efi_gcd_range*range=map->ranges+(top?map->count-1-cursor:cursor);
		if(range->image||range->type!=type||range->base>=limit)continue;
		uint64_t end=MIN(range->base+range->length,limit),base=range->base;
		if(length>end-base)continue;
		if(allocation==efi_gcd_alloc_addr)base=*address;
		else if(top)base=(end-length)&~mask;
		else{
			if(base>UINT64_MAX-mask)continue;
			base=(base+mask)&~mask;
		}
		if((base&mask)||base<range->base||base>end||length>end-base)continue;
		efi_gcd_range owner={.type=type,.image=image,.device=device};
		efi_status status=efi_gcd_map_change(map,base,length,EFI_GCD_ALLOCATE,&owner,NULL,NULL);
		if(status==EFI_SUCCESS)*address=base;
		return status;
	}
	return EFI_NOT_FOUND;
}
