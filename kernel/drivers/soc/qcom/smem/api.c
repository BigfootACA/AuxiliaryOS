/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMEM allocation, query, and driver lifecycle. */

#define TAG "qcom-smem"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#include<kernel/core/of.h>
#else
#include"qcom-smem.h"
#include<stdio.h>
#define SMEM_LEGACY_HWLOCK_ID 3U
static int smem_alloc_private(
	qcom_smem*smem,smem_partition*partition,unsigned item,size_t size
){
	smem_partition_header*header=(smem_partition_header*)partition->base;
	smem_private_entry*entry;
	size_t uncached,cached,aligned,allocation;
	int r=smem_private_find(partition,item,NULL,NULL);
	(void)smem;
	if(r==0)return EEXIST;
	if(r!=ENOENT)return r;
	if(size>SIZE_MAX-7U)return EOVERFLOW;
	aligned=round_up(size,8U);
	if(aligned>UINT32_MAX||aligned>SIZE_MAX-sizeof(*entry))return EOVERFLOW;
	allocation=sizeof(*entry)+aligned;
	uncached=smem_read_le32(header->offset_free_uncached);
	cached=smem_read_le32(header->offset_free_cached);
	if(uncached>cached||allocation>cached-uncached)return ENOSPC;
	entry=(smem_private_entry*)(partition->base+uncached);
	smem_write_le16(entry->canary,SMEM_PRIVATE_CANARY);
	smem_write_le16(entry->item,(uint16_t)item);
	smem_write_le32(entry->size,(uint32_t)aligned);
	smem_write_le16(entry->padding_data,(uint16_t)(aligned-size));
	smem_write_le16(entry->padding_header,0);
	smem_write_le32(entry->reserved,0);
	mem_barrier();
	smem_write_le32(header->offset_free_uncached,(uint32_t)(uncached+allocation));
	return 0;
}

static int smem_alloc_global(qcom_smem*smem,unsigned item,size_t size){
	smem_header*header=(smem_header*)smem->regions[0].base;
	smem_global_entry*entry=&header->toc[item];
	uint32_t available=smem_read_le32(header->available);
	uint32_t free_offset=smem_read_le32(header->free_offset);
	size_t aligned;
	if(smem_read_le32(entry->allocated))return EEXIST;
	if(size>SIZE_MAX-7U)return EOVERFLOW;
	aligned=round_up(size,8U);
	if(aligned>UINT32_MAX||aligned>available||!smem_range_valid(smem->global_heap_size,free_offset,aligned))
		return ENOMEM;
	smem_write_le32(entry->offset,free_offset);
	smem_write_le32(entry->size,(uint32_t)aligned);
	smem_write_le32(entry->aux_base,0);
	mem_barrier();
	smem_write_le32(entry->allocated,1);
	smem_write_le32(header->free_offset,free_offset+(uint32_t)aligned);
	smem_write_le32(header->available,available-(uint32_t)aligned);
	return 0;
}
bool qcom_smem_is_available(void){
	bool available;
	spinlock_lock(&smem_registry_lock);
	available=smem_active&&smem_active->ready&&!smem_active->removing;
	spinlock_unlock(&smem_registry_lock);
	return available;
}

static int smem_allocation_lock(qcom_smem*smem,uintn_t*flags){
	if(smem->hwlock)return hwspin_lock_timeout_irqsave(smem->hwlock,SMEM_HWLOCK_TIMEOUT_MS,flags);
	*flags=spinlock_lock_irqsave(&smem->allocation_lock);
	return 0;
}

static void smem_allocation_unlock(qcom_smem*smem,uintn_t flags){
	if(smem->hwlock)hwspin_unlock_irqrestore(smem->hwlock,flags);
	else spinlock_unlock_irqrestore(&smem->allocation_lock,flags);
}

int qcom_smem_alloc(unsigned host,unsigned item,size_t size){
	qcom_smem*smem;
	smem_partition*partition;
	uintn_t flags=0;
	int r;
	if(!size)return EINVAL;
	if((r=smem_begin(&smem))!=0)return r;
	if(item<SMEM_ITEM_LAST_FIXED||item>=smem->item_count||item>UINT16_MAX){
		r=EINVAL;
		goto done;
	}
	if((r=smem_allocation_lock(smem,&flags))!=0)goto done;
	if(host<SMEM_HOST_COUNT&&smem->partitions[host].base){
		partition=&smem->partitions[host];
		r=smem_alloc_private(smem,partition,item,size);
	}else if(smem->global_partition.base){
		partition=&smem->global_partition;
		r=smem_alloc_private(smem,partition,item,size);
	}else r=smem_alloc_global(smem,item,size);
	smem_allocation_unlock(smem,flags);
done:
	smem_end(smem);
	return r;
}

static int smem_get_global(
	qcom_smem*smem,unsigned item,void**pointer,size_t*item_size
){
	smem_header*header=(smem_header*)smem->regions[0].base;
	smem_global_entry*entry=&header->toc[item];
	uint32_t aux,offset,size;
	if(!smem_read_le32(entry->allocated))return ENXIO;
	aux=smem_read_le32(entry->aux_base)&SMEM_AUX_BASE_MASK;
	offset=smem_read_le32(entry->offset);
	size=smem_read_le32(entry->size);
	for(unsigned i=0;i<smem->region_count;i++){
		smem_region*region=&smem->regions[i];
		size_t limit=i==0?smem->global_heap_size:region->size;
		if(aux&&((uint32_t)region->physical&SMEM_AUX_BASE_MASK)!=aux)continue;
		if(!smem_range_valid(limit,offset,size))return EINVAL;
		*pointer=region->base+offset;
		if(item_size)*item_size=size;
		return 0;
	}
	return ENOENT;
}

void*qcom_smem_get(unsigned host,unsigned item,size_t*size){
	qcom_smem*smem;
	void*pointer=NULL;
	int r;
	if(size)*size=0;
	if((r=smem_begin(&smem))!=0)return smem_pointer_error(r);
	if(item>=smem->item_count||item>UINT16_MAX)r=EINVAL;
	else if(host<SMEM_HOST_COUNT&&smem->partitions[host].base)
		r=smem_private_find(&smem->partitions[host],item,&pointer,size);
	else if(smem->global_partition.base)
		r=smem_private_find(&smem->global_partition,item,&pointer,size);
	else r=smem_get_global(smem,item,&pointer,size);
	smem_end(smem);
	if(r)return smem_pointer_error(r);
	errno=0;
	return pointer;
}

int qcom_smem_get_free_space(unsigned host){
	qcom_smem*smem;
	smem_partition*partition;
	smem_partition_header*header;
	uint32_t uncached,cached,available;
	int error=0,value=0,r;
	if((r=smem_begin(&smem))!=0)return -r;
	if(host<SMEM_HOST_COUNT&&smem->partitions[host].base)
		partition=&smem->partitions[host];
	else partition=smem->global_partition.base?&smem->global_partition:NULL;
	if(partition){
		header=(smem_partition_header*)partition->base;
		uncached=smem_read_le32(header->offset_free_uncached);
		cached=smem_read_le32(header->offset_free_cached);
		if(cached<uncached||cached>partition->size)error=EINVAL;
		else if(cached-uncached>INT_MAX)error=EOVERFLOW;
		else value=(int)(cached-uncached);
	}else{
		available=smem_read_le32(((smem_header*)smem->regions[0].base)->available);
		if(available>smem->global_heap_size)error=EINVAL;
		else if(available>INT_MAX)error=EOVERFLOW;
		else value=(int)available;
	}
	smem_end(smem);
	return error?-error:value;
}

uint64_t qcom_smem_virt_to_phys(const void*pointer){
	qcom_smem*smem;
	uintptr_t address=(uintptr_t)pointer;
	uint64_t physical=0;
	bool found=false;
	int r;
	if(!pointer){
		SETERR(EINVAL);
		return 0;
	}
	if((r=smem_begin(&smem))!=0){
		SETERR(r);
		return 0;
	}
	for(unsigned i=0;i<smem->region_count;i++){
		smem_region*region=&smem->regions[i];
		uintptr_t base=(uintptr_t)region->base;
		if(address>=base&&address-base<region->size){
			physical=region->physical+(address-base);
			found=true;
			break;
		}
	}
	smem_end(smem);
	if(!found)SETERR(ENOENT);else errno=0;
	return physical;
}

int qcom_smem_bust_hwspin_lock_by_host(unsigned host){
	qcom_smem*smem;
	int r;
	if(host==SMEM_HOST_APPS||host>=SMEM_HOST_COUNT)return EINVAL;
	if((r=smem_begin(&smem))!=0)return r;
	r=smem->hwlock?hwspin_lock_bust(smem->hwlock,host+1U):ENOTSUP;
	smem_end(smem);
	return r;
}

int qcom_smem_get_soc_id(uint32_t*id){
	uint8_t*info;
	size_t size;
	if(unlikely(!id))return EINVAL;
	if(!(info=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMEM_SOCINFO_ITEM,&size)))
		return errno?:ENXIO;
	if(size<8U)return EOVERFLOW;
	*id=smem_read_le32(info+4);
	return 0;
}

int qcom_smem_get_feature_code(uint32_t*code){
	uint8_t*info;
	uint32_t value;
	size_t size;
	if(unlikely(!code))return EINVAL;
	if(!(info=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMEM_SOCINFO_ITEM,&size)))
		return errno?:ENXIO;
	if(size<SMEM_SOCINFO_MIN_FEATURE_SIZE)return EOVERFLOW;
	if(smem_read_le32(info)<SMEM_SOCINFO_VERSION_16)return ENOTSUP;
	value=smem_read_le32(info+SMEM_SOCINFO_FEATURE_OFFSET);
	*code=value<=SMEM_SOCINFO_FEATURE_MAX?value:0;
	return 0;
}

int qcom_socinfo_parse_code(const void*data,size_t size,uint32_t*code){
	const uint8_t*info=data;
	uint32_t feature,pcode=0;
	if(!info||!code)return EINVAL;
	if(size<4U)return EOVERFLOW;
	if(smem_read_le32(info)<SMEM_SOCINFO_VERSION_16)return ENOTSUP;
	if(size<SMEM_SOCINFO_MIN_FEATURE_SIZE)return EOVERFLOW;
	feature=smem_read_le32(info+SMEM_SOCINFO_FEATURE_OFFSET);
	if(feature>SMEM_SOCINFO_FEATURE_MAX)feature=0;
	if(feature>=0xf1U){
		if(size<SMEM_SOCINFO_FEATURE_OFFSET+8U)return EOVERFLOW;
		pcode=smem_read_le32(info+SMEM_SOCINFO_FEATURE_OFFSET+4U);
		if(pcode>UINT16_MAX)return ERANGE;
	}
	*code=(pcode<<16)|feature;
	return 0;
}

int qcom_smem_get_soc_code(uint32_t*code){
	const void*info;
	size_t size;
	info=qcom_smem_get(QCOM_SMEM_HOST_ANY,SMEM_SOCINFO_ITEM,&size);
	if(!info)return errno?:ENXIO;
	return qcom_socinfo_parse_code(info,size,code);
}

static void smem_probe_cleanup(qcom_smem*smem){
	if(!smem)return;
	if(smem->hwlock){
		(void)hwspin_lock_free(smem->hwlock);
		smem->hwlock=NULL;
	}
	smem_unmap_regions(smem);
	smem->ptable=NULL;
	smem->ptable_entries=0;
	smem->global_heap_size=0;
	smem->item_count=0;
	memzero(&smem->global_partition,sizeof(smem->global_partition));
	memzero(smem->partitions,sizeof(smem->partitions));
}

static device_mem*smem_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*smem_named_resource(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index;
	if(!tree||!name)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0)return NULL;
	return smem_nth_resource(dev,(unsigned)index);
}

static int smem_borrow_resource(smem_region*region,device_mem*resource){
	if(unlikely(!region||!resource||!resource->base||!resource->length))return EINVAL;
	if(resource->length>SIZE_MAX)return EOVERFLOW;
	*region=(smem_region){
		.base=(uint8_t*)(uintptr_t)resource->base,
		.physical=resource->real,
		.size=(size_t)resource->length,
	};
	return 0;
}

static int smem_borrow_range(
	smem_region*region,device*dev,uint64_t physical,size_t size
){
	for(device_mem*resource=dev?dev->res:NULL;resource;resource=resource->next){
		uint64_t offset;
		if(!resource->base||!resource->length||physical<resource->real)continue;
		offset=physical-resource->real;
		if(offset>resource->length||size>resource->length-offset)continue;
		*region=(smem_region){
			.base=(uint8_t*)(uintptr_t)resource->base+(size_t)offset,
			.physical=physical,
			.size=size,
		};
		return 0;
	}
	return ENOENT;
}

static uint64_t smem_read_le64(const void*pointer){
	const uint8_t*bytes=pointer;
	return (uint64_t)smem_read_le32(bytes)|((uint64_t)smem_read_le32(bytes+4U)<<32);
}

static int smem_target_region(qcom_smem*smem,smem_region*region,uint32_t*max_items){
	device_mem*pointer=smem_named_resource(smem->dev,"smem_targ_info_reg");
	smem_region target={0};
	uint64_t target_physical,physical;
	uint32_t size,items;
	int r;
	if(!pointer)return ENOENT;
	if(pointer->length<8U)return ERANGE;
	target_physical=(uint64_t)mmio_read32((void*)(uintptr_t)pointer->base)|
		((uint64_t)mmio_read32((void*)(uintptr_t)(pointer->base+4U))<<32);
	if(!target_physical)return ENOENT;
	if((r=smem_map_physical(&target,target_physical,sizeof(smem_target_info)))!=0)return r;
	if(smem_read_le32(target.base)!=UINT32_C(0x49494953)){
		r=ENODEV;
		goto done;
	}
	size=smem_read_le32(target.base+4U);
	physical=smem_read_le64(target.base+8U);
	items=smem_read_le32(target.base+16U);
	if(!physical||!size){
		r=EINVAL;
		goto done;
	}
	r=smem_borrow_range(region,smem->dev,physical,size);
	if(r==ENOENT)r=smem_map_physical(region,physical,size);
	if(!r&&max_items)*max_items=items;
done:
	if(target.owned_mapping&&target.mapping)vfree(target.mapping);
	return r;
}

static int smem_init_regions(qcom_smem*smem,uint32_t*max_items){
	device_mem*resource;
	unsigned resources=0;
	char name[24];
	int r;
	for(resource=smem->dev->res;resource;resource=resource->next)resources++;
	if(resources>UINT_MAX-2U)return EOVERFLOW;
	smem->region_capacity=MAX(resources+2U,2U);
	smem->regions=zalloc((size_t)smem->region_capacity*sizeof(*smem->regions));
	if(!smem->regions)return ENOMEM;
	r=smem_target_region(smem,&smem->regions[0],max_items);
	if(r==ENOENT){
		resource=smem_named_resource(smem->dev,"smem");
		if(!resource)resource=smem->dev->res;
		if(resource)r=smem_borrow_resource(&smem->regions[0],resource);
		else r=smem_resolve_region(smem,"memory-region",&smem->regions[0]);
	}
	if(r)return r;
	smem->region_count=1;
	for(unsigned index=1;;index++){
		if(snprintf(name,sizeof(name),"aux-mem%u",index)<0)return EOVERFLOW;
		resource=smem_named_resource(smem->dev,name);
		if(!resource)break;
		if(smem->region_count>=smem->region_capacity)return EOVERFLOW;
		if((r=smem_borrow_resource(&smem->regions[smem->region_count],resource))!=0)return r;
		smem->region_count++;
	}
	if(of_count_u32(&smem->dev->of,"qcom,rpm-msg-ram")>0){
		if(smem->region_count>=smem->region_capacity)return EOVERFLOW;
		if((r=smem_resolve_region(smem,"qcom,rpm-msg-ram",&smem->regions[smem->region_count]))!=0)return r;
		smem->region_count++;
	}
	return 0;
}

static int qcom_smem_probe(device*dev){
	qcom_smem*smem;
	smem_header*header;
	fdt tree;
	uint32_t version,free_offset,available,item_count=SMEM_ITEM_COUNT,target_items=0;
	uint64_t heap_size;
	uintn_t flags=0;
	int hwlock_id,r,ptable_result;
	if(unlikely(!dev||!(smem=dev->data)))return EINVAL;
	memzero(smem,sizeof(*smem));
	smem->dev=dev;
	spinlock_init(&smem->allocation_lock);
	if((r=smem_init_regions(smem,&target_items))!=0)goto fail;
	if(smem->regions[0].size<SMEM_TOC_SIZE){
		r=ERANGE;
		goto fail;
	}
	header=(smem_header*)smem->regions[0].base;
	if(smem_read_le32(header->initialized)!=1U||smem_read_le32(header->reserved)!=0U){
		r=ENODEV;
		spinlock_lock(&smem_registry_lock);
		if(!smem_active)smem_unavailable=ENODEV;
		spinlock_unlock(&smem_registry_lock);
		goto fail;
	}
	tree=of_node_get_fdt(&dev->of);
	hwlock_id=of_hwspin_lock_get_id(&dev->of,0);
	if(hwlock_id>=0){
		if(!(smem->hwlock=hwspin_lock_request_specific((unsigned)hwlock_id))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=hwspin_lock_timeout_irqsave(smem->hwlock,SMEM_HWLOCK_TIMEOUT_MS,&flags))!=0)goto fail;
	}else if(hwlock_id==-ENOENT&&tree&&of_node_offset_by_compatible(tree,-1,"qcom,ipc-spinlock-sfpb")>=0){
		if(!(smem->hwlock=hwspin_lock_request_specific(SMEM_LEGACY_HWLOCK_ID))){
			r=errno==ENOENT?EPROBE_DEFER:errno?:EPROBE_DEFER;
			if(r==EPROBE_DEFER){
				of_node supplier={.fdt=dev->of.fdt,.node=of_node_offset_by_compatible(tree,-1,"qcom,ipc-spinlock-sfpb")};
				device_defer_supplier(dev,&supplier,"hwlocks");
			}
			goto fail;
		}
		if((r=hwspin_lock_timeout_irqsave(smem->hwlock,SMEM_HWLOCK_TIMEOUT_MS,&flags))!=0)goto fail;
	} else if (hwlock_id != -ENOENT) {
		r = -hwlock_id;
		goto fail;
	}
	version=smem_read_le32(header->version[SMEM_MASTER_SBL_VERSION_INDEX]);
	free_offset=smem_read_le32(header->free_offset);
	available=smem_read_le32(header->available);
	heap_size=(uint64_t)free_offset+available;
	ptable_result=smem_parse_ptable(smem);
	if(ptable_result!=0&&ptable_result!=ENOENT){
		r=ptable_result;
		goto unlock_fail;
	}
	switch(version>>16){
		case SMEM_GLOBAL_HEAP_VERSION:
			if(heap_size>smem->regions[0].size){
				r=ERANGE;
				goto unlock_fail;
			}
			smem->global_heap_size=(size_t)heap_size;
			if(smem->global_heap_size<sizeof(smem_header)||free_offset<sizeof(smem_header)){
				r=ERANGE;
				goto unlock_fail;
			}
			smem->item_count=SMEM_ITEM_COUNT;
			memzero(&smem->global_partition,sizeof(smem->global_partition));
			break;
		case SMEM_GLOBAL_PART_VERSION:
			if(ptable_result!=0||!smem->global_partition.base){
				r=EINVAL;
				goto unlock_fail;
			}
			if(target_items)item_count=target_items;
			else if((r=smem_read_item_count(smem,&item_count))!=0)goto unlock_fail;
			if(item_count<SMEM_ITEM_LAST_FIXED||item_count>SMEM_MAX_ITEM_COUNT){
				r=ERANGE;
				goto unlock_fail;
			}
			smem->item_count=item_count;
			break;
		default:
			r=ENOTSUP;
			goto unlock_fail;
	}
	if(smem->hwlock)hwspin_unlock_irqrestore(smem->hwlock,flags);
	spinlock_lock(&smem_registry_lock);
	if(smem_active){
		spinlock_unlock(&smem_registry_lock);
		r=EBUSY;
		goto fail;
	}
	smem->ready=true;
	smem->removing=false;
	smem_active=smem;
	smem_unavailable=0;
	spinlock_unlock(&smem_registry_lock);
	dev_info(
		dev,"Qualcomm SMEM v%u, %u items, %u regions",
		version>>16,smem->item_count,smem->region_count
	);
	return 0;
unlock_fail:
	if(smem->hwlock)hwspin_unlock_irqrestore(smem->hwlock,flags);
fail:
	smem_probe_cleanup(smem);
	return r;
}

static int qcom_smem_remove(device*dev){
	qcom_smem*smem=dev?dev->data:NULL;
	int r;
	if(unlikely(!smem))return EINVAL;
	spinlock_lock(&smem_registry_lock);
	if(smem_active!=smem||!smem->ready){
		spinlock_unlock(&smem_registry_lock);
		return ENODEV;
	}
	if(smem->api_users||smem->removing){
		spinlock_unlock(&smem_registry_lock);
		return EBUSY;
	}
	smem->removing=true;
	smem->ready=false;
	smem_active=NULL;
	smem_unavailable=EPROBE_DEFER;
	spinlock_unlock(&smem_registry_lock);
	if(smem->hwlock&&(r=hwspin_lock_free(smem->hwlock))!=0){
		spinlock_lock(&smem_registry_lock);
		smem_active=smem;
		smem_unavailable=0;
		smem->ready=true;
		smem->removing=false;
		spinlock_unlock(&smem_registry_lock);
		return r;
	}
	smem->hwlock=NULL;
	smem_unmap_regions(smem);
	smem->ptable=NULL;
	smem->ptable_entries=0;
	memzero(&smem->global_partition,sizeof(smem->global_partition));
	memzero(smem->partitions,sizeof(smem->partitions));
	return 0;
}

#endif
static const of_match qcom_smem_matches[]={
	{"qcom,smem",NULL},{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_smem_acpi,qcom_smem_matches,false);
#else
extern const struct driver_acpi_ops qcom_smem_acpi;

static driver qcom_smem_driver={
	.acpi=&qcom_smem_acpi,
	.id="qcom-smem",
	.name="Qualcomm Shared Memory Manager",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_smem),
	.probe=qcom_smem_probe,
	.remove=qcom_smem_remove,
	.of=(of_match*)qcom_smem_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_smem_driver);
#endif
