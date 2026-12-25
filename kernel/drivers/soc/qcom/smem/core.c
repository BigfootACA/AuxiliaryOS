/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Shared Memory Manager, adapted from Linux mainline smem.c. */

#define TAG "qcom-smem"
#include"qcom-smem.h"

static const uint8_t smem_ptable_magic[4]={'$','T','O','C'};
static const uint8_t smem_partition_magic[4]={'$','P','R','T'};
static const uint8_t smem_info_magic[4]={'S','I','I','I'};
spinlock smem_registry_lock=spinlock_initiator;
qcom_smem*smem_active;
int smem_unavailable=EPROBE_DEFER;

static_assert(sizeof(smem_global_entry)==16,"SMEM global entry layout");
static_assert(sizeof(smem_header)==8400,"SMEM header layout");
static_assert(sizeof(smem_ptable_entry)==48,"SMEM ptable entry layout");
static_assert(sizeof(smem_ptable_header)==32,"SMEM ptable layout");
static_assert(sizeof(smem_partition_header)==32,"SMEM partition layout");
static_assert(sizeof(smem_private_entry)==16,"SMEM private entry layout");
static_assert(sizeof(smem_info)==18,"SMEM info layout");
static_assert(sizeof(smem_target_info)==20,"SMEM target info layout");

uint16_t smem_read_le16(const void*pointer){
	const uint8_t*p=pointer;
	return (uint16_t)mmio_read8((void*)(p+0))|
		((uint16_t)mmio_read8((void*)(p+1))<<8);
}

uint32_t smem_read_le32(const void*pointer){
	const uint8_t*p=pointer;
	return (uint32_t)mmio_read8((void*)(p+0))|
		((uint32_t)mmio_read8((void*)(p+1))<<8)|
		((uint32_t)mmio_read8((void*)(p+2))<<16)|
		((uint32_t)mmio_read8((void*)(p+3))<<24);
}

void smem_write_le16(void*pointer,uint16_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
}

void smem_write_le32(void*pointer,uint32_t value){
	uint8_t*p=pointer;
	mmio_write8(p+0,(uint8_t)value);
	mmio_write8(p+1,(uint8_t)(value>>8));
	mmio_write8(p+2,(uint8_t)(value>>16));
	mmio_write8(p+3,(uint8_t)(value>>24));
}

static bool smem_magic_equal(const void*pointer,const uint8_t magic[4]){
	const uint8_t*p=pointer;
	for(unsigned i=0;i<4;i++)if(mmio_read8((void*)(p+i))!=magic[i])return false;
	return true;
}

bool smem_range_valid(size_t total,uint64_t offset,uint64_t length){
	return offset<=total&&length<=total-offset;
}

static bool smem_power_of_two(size_t value){
	return value&&!(value&(value-1U));
}

int smem_begin(qcom_smem**out){
	qcom_smem*smem;
	int r=0;
	if(unlikely(!out))return EINVAL;
	spinlock_lock(&smem_registry_lock);
	smem=smem_active;
	if(!smem||!smem->ready||smem->removing)r=smem_unavailable;
	else if(smem->api_users==UINT_MAX)r=EOVERFLOW;
	else smem->api_users++;
	spinlock_unlock(&smem_registry_lock);
	if(!r)*out=smem;
	return r;
}

void smem_end(qcom_smem*smem){
	spinlock_lock(&smem_registry_lock);
	if(smem&&smem->api_users)smem->api_users--;
	spinlock_unlock(&smem_registry_lock);
}

void*smem_pointer_error(int error){
	errno=error;
	return NULL;
}

int smem_map_physical(
	smem_region*region,uint64_t physical,uint64_t length
){
	memory_map item;
	mem_type type=MEM_RESERVED;
	memory_map_flags flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	uint64_t aligned,delta,total;
	void*mapping;
	if(unlikely(!region||!length||length>SIZE_MAX||physical>UINTN_MAX))
		return ERANGE;
	aligned=physical&~(uint64_t)(PAGE_SIZE-1U);
	delta=physical-aligned;
	if(length>UINT64_MAX-delta)return EOVERFLOW;
	total=delta+length;
	if(total>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	total=round_up((size_t)total,PAGE_SIZE);
	if(aligned>UINTN_MAX||total>SIZE_MAX)return ERANGE;
	/* Match an existing MMIO mapping (e.g. IMEM target info) to avoid attribute conflict. */
	if(mm_lookup_phy_map_item(&item,aligned)&&item.type==MEM_MMIO&&
		aligned>=item.base&&aligned-item.base<=item.size&&
		total<=item.size-(aligned-item.base)){
		type=MEM_MMIO;
		flags.num=MEM_FLAG_RW;
	}
	mapping=vmap_phys((uintn_t)aligned,(size_t)total,type,flags);
	if(!mapping)return errno?:ENOMEM;
	*region=(smem_region){
		.base=(uint8_t*)mapping+(size_t)delta,
		.mapping=mapping,
		.mapping_size=(size_t)total,
		.physical=physical,
		.size=(size_t)length,
		.owned_mapping=true,
	};
	return 0;
}

int smem_resolve_region(
	qcom_smem*smem,const char*property,smem_region*region
){
	of_phandle_args args;
	uint64_t physical,length;
	int r;
	if((r=of_parse_phandle_with_fixed_args(&smem->dev->of,property,0,0,&args))!=0)return r;
	if((r=of_reserved_memory_claim(&args.node)))return r;
	if(!of_get_reg(&args.node,0,&physical,&length))return EINVAL;
	return smem_map_physical(region,physical,length);
}

void smem_unmap_regions(qcom_smem*smem){
	if(!smem)return;
	for(unsigned i=0;i<smem->region_capacity;i++){
		smem_region*region=&smem->regions[i];
		if(region->owned_mapping&&region->mapping)vfree(region->mapping);
		memzero(region,sizeof(*region));
	}
	free(smem->regions);
	smem->regions=NULL;
	smem->region_capacity=0;
	smem->region_count=0;
}

static smem_ptable_entry*smem_ptable_entry_at(qcom_smem*smem,unsigned index){
	return (smem_ptable_entry*)(smem->ptable+sizeof(smem_ptable_header)+
		(size_t)index*sizeof(smem_ptable_entry));
}

static int smem_validate_partition_header(
	qcom_smem*smem,const smem_ptable_entry*entry,smem_partition*partition
){
	smem_partition_header*header;
	uint32_t offset=smem_read_le32(entry->offset);
	uint32_t size=smem_read_le32(entry->size);
	uint32_t uncached,cached,cacheline;
	uint16_t host0=smem_read_le16(entry->host0);
	uint16_t host1=smem_read_le16(entry->host1);
	if(!smem_range_valid(smem->regions[0].size,offset,size)||size<sizeof(*header))return ERANGE;
	header=(smem_partition_header*)(smem->regions[0].base+offset);
	if(!smem_magic_equal(header->magic,smem_partition_magic))return EINVAL;
	if(smem_read_le16(header->host0)!=host0||smem_read_le16(header->host1)!=host1||smem_read_le32(header->size)!=size)return EINVAL;
	uncached=smem_read_le32(header->offset_free_uncached);
	cached=smem_read_le32(header->offset_free_cached);
	cacheline=smem_read_le32(entry->cacheline);
	if(uncached<sizeof(*header)||uncached>size||cached<uncached||cached>size)
		return EINVAL;
	if(!smem_power_of_two(cacheline)||cacheline<4U||cacheline>4096U||cacheline>size)return EINVAL;
	if(partition)*partition=(smem_partition){
		.base=(uint8_t*)header,
		.physical=smem->regions[0].physical+offset,
		.size=size,
		.cacheline=cacheline,
	};
	return 0;
}

int smem_parse_ptable(qcom_smem*smem){
	smem_ptable_header*header;
	smem_partition temporary;
	unsigned entries;
	size_t table_offset;
	bool global_found=false;
	if(unlikely(!smem||!smem->regions||!smem->region_count||!smem->regions[0].base))return EINVAL;
	if(smem->regions[0].size<SMEM_TOC_SIZE)return ERANGE;
	table_offset=smem->regions[0].size-SMEM_TOC_SIZE;
	smem->ptable=smem->regions[0].base+table_offset;
	header=(smem_ptable_header*)smem->ptable;
	if(!smem_magic_equal(header->magic,smem_ptable_magic)){
		smem->ptable=NULL;
		return ENOENT;
	}
	if(smem_read_le32(header->version)!=1U)return ENOTSUP;
	entries=smem_read_le32(header->num_entries);
	if(entries>(SMEM_TOC_SIZE-sizeof(*header))/sizeof(smem_ptable_entry))
		return EOVERFLOW;
	if(sizeof(*header)+(size_t)entries*sizeof(smem_ptable_entry)>SMEM_TOC_SIZE)return EOVERFLOW;
	smem->ptable_entries=entries;
	for(unsigned i=0;i<entries;i++){
		smem_ptable_entry*entry=smem_ptable_entry_at(smem,i);
		uint32_t offset=smem_read_le32(entry->offset);
		uint32_t size=smem_read_le32(entry->size);
		uint16_t host0=smem_read_le16(entry->host0);
		uint16_t host1=smem_read_le16(entry->host1);
		uint64_t end=(uint64_t)offset+size;
		if(!offset||!size)continue;
		if(end>smem->regions[0].size)return ERANGE;
		for(unsigned j=0;j<i;j++){
			smem_ptable_entry*other=smem_ptable_entry_at(smem,j);
			uint32_t other_offset=smem_read_le32(other->offset);
			uint32_t other_size=smem_read_le32(other->size);
			uint16_t other_host0=smem_read_le16(other->host0);
			uint16_t other_host1=smem_read_le16(other->host1);
			uint64_t other_end=(uint64_t)other_offset+other_size;
			if(!other_offset&&!other_size)continue;
			if(offset<other_end&&other_offset<end)return EINVAL;
			if((host0==other_host0&&host1==other_host1)||(host0==other_host1&&host1==other_host0))return EEXIST;
		}
		if(host0==SMEM_GLOBAL_HOST||host1==SMEM_GLOBAL_HOST){
			if(host0!=SMEM_GLOBAL_HOST||host1!=SMEM_GLOBAL_HOST||global_found)
				return EINVAL;
			if(smem_validate_partition_header(smem,entry,&temporary)!=0)
				return EINVAL;
			smem->global_partition=temporary;
			global_found=true;
		}else if(host0==SMEM_HOST_APPS||host1==SMEM_HOST_APPS){
			uint16_t remote=host0==SMEM_HOST_APPS?host1:host0;
			if(remote>=SMEM_HOST_COUNT||remote==SMEM_HOST_APPS||smem->partitions[remote].base)return EINVAL;
			if(smem_validate_partition_header(smem,entry,&temporary)!=0)
				return EINVAL;
			smem->partitions[remote]=temporary;
		}
	}
	return 0;
}

int smem_read_item_count(qcom_smem*smem,uint32_t*count){
	smem_info*info;
	size_t offset;
	uint32_t value;
	if(unlikely(!smem||!count||!smem->ptable))return EINVAL;
	offset=sizeof(smem_ptable_header)+
		(size_t)smem->ptable_entries*sizeof(smem_ptable_entry);
	*count=SMEM_ITEM_COUNT;
	if(offset>SMEM_TOC_SIZE||sizeof(*info)>SMEM_TOC_SIZE-offset)return 0;
	info=(smem_info*)(smem->ptable+offset);
	if(!smem_magic_equal(info->magic,smem_info_magic))return 0;
	value=smem_read_le16(info->num_items);
	if(value<SMEM_ITEM_LAST_FIXED||value>SMEM_MAX_ITEM_COUNT)return EINVAL;
	*count=value;
	return 0;
}

int smem_private_find(
	const smem_partition*partition,unsigned item,void**pointer,size_t*item_size
){
	smem_partition_header*header=(smem_partition_header*)partition->base;
	size_t uncached=smem_read_le32(header->offset_free_uncached);
	size_t cached=smem_read_le32(header->offset_free_cached);
	size_t position=sizeof(*header),header_stride;
	if(uncached<position||uncached>partition->size||cached<uncached||cached>partition->size)return EINVAL;
	while(position<uncached){
		smem_private_entry*entry;
		size_t data_size,padding_header,padding_data,next,data_offset;
		if(sizeof(*entry)>uncached-position)return EINVAL;
		entry=(smem_private_entry*)(partition->base+position);
		if(smem_read_le16(entry->canary)!=SMEM_PRIVATE_CANARY)return EINVAL;
		data_size=smem_read_le32(entry->size);
		padding_header=smem_read_le16(entry->padding_header);
		padding_data=smem_read_le16(entry->padding_data);
		if(padding_data>data_size||padding_header>partition->size)return EINVAL;
		data_offset=position+sizeof(*entry);
		if(padding_header>SIZE_MAX-data_offset)return EOVERFLOW;
		data_offset+=padding_header;
		if(data_size>SIZE_MAX-data_offset)return EOVERFLOW;
		next=data_offset+data_size;
		if(next<=position||next>uncached)return EINVAL;
		if(smem_read_le16(entry->item)==item){
			if(pointer)*pointer=partition->base+data_offset;
			if(item_size)*item_size=data_size-padding_data;
			return 0;
		}
		position=next;
	}
	if(position!=uncached)return EINVAL;
	header_stride=round_up(sizeof(smem_private_entry),partition->cacheline);
	if(!header_stride||header_stride>partition->size)return EINVAL;
	if(cached==partition->size)return ENOENT;
	position=partition->size-header_stride;
	if(cached>position)return EINVAL;
	/* An entry's data lies below its header, and the free space ends where the last data starts. */
	while(position>cached){
		smem_private_entry*entry;
		size_t data_size,padding_data,data_offset;
		if(position>partition->size-sizeof(*entry))return EINVAL;
		entry=(smem_private_entry*)(partition->base+position);
		if(smem_read_le16(entry->canary)!=SMEM_PRIVATE_CANARY)return EINVAL;
		data_size=smem_read_le32(entry->size);
		padding_data=smem_read_le16(entry->padding_data);
		if(padding_data>data_size||data_size>position)return EINVAL;
		data_offset=position-data_size;
		if(data_offset<cached)return EINVAL;
		if(smem_read_le16(entry->item)==item){
			if(pointer)*pointer=partition->base+data_offset;
			if(item_size)*item_size=data_size-padding_data;
			return 0;
		}
		if(data_offset-cached<=header_stride)break;
		position=data_offset-header_stride;
	}
	return ENOENT;
}
