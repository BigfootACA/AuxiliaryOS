/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm Last Level Cache Controller, adapted from Linux llcc-qcom.c. */

#include"llcc-internal.h"
#include<kernel/core/of.h>
#include<kernel/firmware/smbios-platform.h>

#define LLCC_ACTIVATE                   BIT(0)
#define LLCC_DEACTIVATE                 BIT(1)
#define LLCC_ACT_CLEAR                  BIT(0)
#define LLCC_ACT_COMPLETE               BIT(4)
#define LLCC_ACT_TRIGGER                BIT(0)
#define LLCC_ACT_OPCODE_SHIFT           1U
#define LLCC_ATTR1_PROBE_SHIFT          2U
#define LLCC_ATTR1_FIXED_SHIFT          3U
#define LLCC_ATTR1_PRIORITY_SHIFT       4U
#define LLCC_ATTR1_MAX_CAP_SHIFT        16U
#define LLCC_ATTR0_RES_MASK             0xffffU
#define LLCC_ATTR0_BONUS_SHIFT          16U
#define LLCC_ATTR2_PROBE_MASK           BIT(4)
#define LLCC_ATTR2_FIXED_MASK           BIT(8)
#define LLCC_ATTR2_PRIORITY_SHIFT       12U
#define LLCC_ATTR2_PRIORITY_MASK        (7U<<LLCC_ATTR2_PRIORITY_SHIFT)
#define LLCC_ATTR2_PARENT_SHIFT         16U
#define LLCC_ATTR2_PARENT_MASK          (0x3fU<<LLCC_ATTR2_PARENT_SHIFT)
#define LLCC_ATTR2_GROUP                BIT(24)

#define LLCC_TRP_ACT_CTRL(n)            ((size_t)(n)*0x1000U)
#define LLCC_TRP_ACT_CLEAR(n)           (8U+(size_t)(n)*0x1000U)
#define LLCC_TRP_STATUS(n)              (4U+(size_t)(n)*0x1000U)
#define LLCC_TRP_ATTR0(n)               (0x21000U+8U*(size_t)(n))
#define LLCC_TRP_ATTR1(n)               (0x21004U+8U*(size_t)(n))
#define LLCC_TRP_ATTR2(n)               (0x21100U+4U*(size_t)(n))
#define LLCC_SCID_DIS_CAP_ALLOC         0x21f00U
#define LLCC_PCB_ACT                    0x21f04U
#define LLCC_ALGO_STALE                 0x21f0cU
#define LLCC_ALGO_STALE_CAP             0x21f10U
#define LLCC_ALGO_MRU_UNCAP             0x21f14U
#define LLCC_ALGO_MRU_ROLLOVER          0x21f18U
#define LLCC_ALGO_ALLOC_ONEWAY          0x21f1cU
#define LLCC_WRITE_SCID                 0x21f20U
#define LLCC_ALGO_OVCAP                 0x21f24U
#define LLCC_ALGO_OVCAP_PRIO            0x21f28U
#define LLCC_WRITE_SCID_CACHEABLE       0x21f2cU
#define LLCC_ALGO_VICT_PRIO             0x21f30U

#define LLCC_VERSION_2_0                0x02000000U
#define LLCC_VERSION_2_1                0x02010000U
#define LLCC_VERSION_4_1                0x04010000U
#define LLCC_VERSION_6_0                0x06000000U
#define LLCC_BANK_COUNT_MASK            0xf0000000U
#define LLCC_BANK_COUNT_SHIFT           28U

static spinlock llcc_registry_lock=spinlock_initiator;
static qcom_llcc*llcc_active;

static device_mem*llcc_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static int llcc_region_read(const llcc_mmio_region*region,size_t offset,u32*value){
	if(unlikely(!region||!value||!region->base||offset>region->size||sizeof(*value)>region->size-offset))return ERANGE;
	*value=mmio_read32(region->base+offset);
	return 0;
}

static int llcc_region_write(const llcc_mmio_region*region,size_t offset,u32 value){
	if(unlikely(!region||!region->base||offset>region->size||sizeof(value)>region->size-offset))return ERANGE;
	mmio_write32(region->base+offset,value);
	return 0;
}

static int llcc_read(qcom_llcc*llcc,size_t offset,u32*value){
	if(llcc)
		return llcc_region_read(&llcc->broadcast,offset,value);
	return EINVAL;
}

static int llcc_write(qcom_llcc*llcc,size_t offset,u32 value){
	if(llcc)
		return llcc_region_write(&llcc->broadcast,offset,value);
	return EINVAL;
}

static int llcc_update(qcom_llcc*llcc,size_t offset,u32 mask,u32 value){
	u32 old;
	CHKRET(llcc_read(llcc,offset,&old));
	return llcc_write(llcc,offset,(old&~mask)|(value&mask));
}

static int llcc_poll_region(
	const llcc_mmio_region*region,size_t offset,u32 mask,bool set
){
	u32 value;
	for(unsigned i=0;i<100000U;i++){
		if(llcc_region_read(region,offset,&value)!=0)return ERANGE;
		if(!!(value&mask)==set)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static bool llcc_desc_valid(qcom_llcc*llcc,const llcc_slice_desc*desc){
	uintptr_t address,base,bytes;
	if(!llcc||!desc||!llcc->descs||!llcc->num_slices||llcc->num_slices>SIZE_MAX/sizeof(*llcc->descs))return false;
	address=(uintptr_t)desc;
	base=(uintptr_t)llcc->descs;
	bytes=llcc->num_slices*sizeof(*llcc->descs);
	return address>=base&&address-base<bytes&&(address-base)%sizeof(*llcc->descs)==0U;
}

static bool llcc_operation_valid(qcom_llcc*llcc,const llcc_slice_desc*desc){
	bool valid;
	spinlock_lock(&llcc_registry_lock);
	valid=llcc&&llcc==llcc_active&&llcc->registered&&!llcc->removing&&llcc_desc_valid(llcc,desc);
	spinlock_unlock(&llcc_registry_lock);
	return valid;
}

static int llcc_update_activation(
	qcom_llcc*llcc,u32 slice,u32 opcode,u32 opposite
){
	size_t control=LLCC_TRP_ACT_CTRL(slice),status=LLCC_TRP_STATUS(slice);
	u32 value=(opcode<<LLCC_ACT_OPCODE_SHIFT)|LLCC_ACT_TRIGGER;
	const llcc_mmio_region*complete;
	int r;
	if((r=llcc_write(llcc,control,value))!=0||(r=llcc_write(llcc,control,value&~LLCC_ACT_TRIGGER))!=0)return r;
	if(llcc->version>=LLCC_VERSION_4_1){
		complete=llcc->broadcast_and.base?&llcc->broadcast_and:&llcc->broadcast;
		if((r=llcc_poll_region(complete,status,LLCC_ACT_COMPLETE,true))!=0)
			return r;
	}
	if((r=llcc_poll_region(&llcc->broadcast,status,opposite,false))!=0)return r;
	if(llcc->version>=LLCC_VERSION_4_1)
		return llcc_write(llcc,LLCC_TRP_ACT_CLEAR(slice),LLCC_ACT_CLEAR);
	return 0;
}

llcc_slice_desc*llcc_slice_getd(uint32_t usecase_id){
	qcom_llcc*llcc;
	llcc_slice_desc*desc=NULL;
	spinlock_lock(&llcc_registry_lock);
	llcc=llcc_active;
	if(llcc&&llcc->registered&&!llcc->removing)for(size_t i=0;i<llcc->num_slices;i++)
		if(llcc->slices[i].usecase_id==usecase_id){
			desc=&llcc->descs[i];
			break;
		}
	spinlock_unlock(&llcc_registry_lock);
	if(!desc)SETERR(llcc&&llcc->registered?ENODEV:EPROBE_DEFER);
	return desc;
}

void llcc_slice_putd(llcc_slice_desc*desc){
	(void)desc;
}

int qcom_llcc_system_cache(uint64_t*bytes,unsigned*ways){
	qcom_llcc*llcc;
	int r=ENODEV;
	spinlock_lock(&llcc_registry_lock);
	llcc=llcc_active;
	if(llcc&&llcc->registered&&!llcc->removing&&llcc->config->cache_kb){
		*bytes=(uint64_t)llcc->config->cache_kb*1024U;
		*ways=0;
		for(size_t i=0;i<llcc->num_slices;i++)if(llcc->slices[i].usecase_id==LLCC_CPUSS)
			*ways=(unsigned)__builtin_popcount(llcc->slices[i].bonus_ways|llcc->slices[i].res_ways);
		r=0;
	}
	spinlock_unlock(&llcc_registry_lock);
	return r;
}

static void llcc_smbios(smbios_platform_info*info){
	uint64_t bytes;
	unsigned ways;
	if(qcom_llcc_system_cache(&bytes,&ways))return;
	info->system_cache_kb=(uint32_t)(bytes/1024U);
	info->system_cache_ways=ways;
}

static const smbios_platform_source llcc_smbios_source={.describe=llcc_smbios};
REGISTER_SMBIOS_PLATFORM_SOURCE(llcc_smbios_source);

int llcc_slice_activate(llcc_slice_desc*desc){
	qcom_llcc*llcc;
	int r=0;
	spinlock_lock(&llcc_registry_lock);
	llcc=llcc_active;
	if(!llcc||!llcc->registered||llcc->removing||!llcc_desc_valid(llcc,desc)){
		spinlock_unlock(&llcc_registry_lock);
		return llcc?EINVAL:ENODEV;
	}
	spinlock_unlock(&llcc_registry_lock);
	if((r=mutex_lock(&llcc->lock))!=0)return r;
	if(!llcc_operation_valid(llcc,desc)){
		mutex_unlock(&llcc->lock);
		return ENODEV;
	}
	if(!desc->refcount){
		r=llcc_update_activation(llcc,desc->slice_id,LLCC_ACTIVATE,LLCC_DEACTIVATE);
		if(!r)desc->refcount=1;
	}else if(desc->refcount==UINT_MAX)r=EOVERFLOW;
	else desc->refcount++;
	mutex_unlock(&llcc->lock);
	return r;
}

int llcc_slice_deactivate(llcc_slice_desc*desc){
	qcom_llcc*llcc;
	int r=0;
	spinlock_lock(&llcc_registry_lock);
	llcc=llcc_active;
	if(!llcc||!llcc->registered||llcc->removing||!llcc_desc_valid(llcc,desc)){
		spinlock_unlock(&llcc_registry_lock);
		return llcc?EINVAL:ENODEV;
	}
	spinlock_unlock(&llcc_registry_lock);
	if((r=mutex_lock(&llcc->lock))!=0)return r;
	if(!llcc_operation_valid(llcc,desc)){
		mutex_unlock(&llcc->lock);
		return ENODEV;
	}
	if(!desc->refcount)r=EALREADY;
	else if(desc->refcount>1)desc->refcount--;
	else{
		r=llcc_update_activation(llcc,desc->slice_id,LLCC_DEACTIVATE,LLCC_ACTIVATE);
		if(!r)desc->refcount=0;
	}
	mutex_unlock(&llcc->lock);
	return r;
}

int llcc_get_slice_id(const llcc_slice_desc*desc){
	if(desc&&desc->slice_id<=INT_MAX)return (int)desc->slice_id;
	if(desc)return SETERR(ERANGE);
	return SETERR(EINVAL);
}

size_t llcc_get_slice_size(const llcc_slice_desc*desc){
	return desc?desc->slice_size:0;
}

static u32 llcc_bool_bit(bool enabled,u32 slice){
	return enabled&&slice<32U?BIT(slice):0;
}

static int llcc_capacity_units(qcom_llcc*llcc,const llcc_slice_config*slice,u32*result){
	uint64_t capacity;
	if(!llcc||!slice||!result||!llcc->num_banks)return EINVAL;
	capacity=(uint64_t)slice->max_cap*1024U/llcc->num_banks;
	capacity>>=6U;
	if(capacity>UINT32_MAX)return ERANGE;
	*result=(u32)capacity;
	return 0;
}

static int llcc_program_legacy(qcom_llcc*llcc,const llcc_slice_config*slice){
	const qcom_llcc_config*config=llcc->config;
	u32 attr0,attr1,attr2,max_cap,bit;
	unsigned cap_shift=config->max_cap_shift?:LLCC_ATTR1_MAX_CAP_SHIFT;
	int r;
	if(cap_shift>=32U)return ERANGE;
	attr1=slice->cache_mode|
		(slice->probe_target_ways<<LLCC_ATTR1_PROBE_SHIFT)|
		((u32)slice->fixed_size<<LLCC_ATTR1_FIXED_SHIFT)|
		(slice->priority<<LLCC_ATTR1_PRIORITY_SHIFT);
	if((r=llcc_capacity_units(llcc,slice,&max_cap))!=0)return r;
	if(max_cap>(UINT32_MAX>>cap_shift))return ERANGE;
	attr1|=max_cap<<cap_shift;
	if((r=llcc_write(llcc,LLCC_TRP_ATTR1(slice->slice_id),attr1))!=0)return r;
	if(llcc->version>=LLCC_VERSION_4_1){
		attr0=slice->res_ways;
		attr2=slice->bonus_ways;
		if((r=llcc_write(llcc,LLCC_TRP_ATTR0(slice->slice_id),attr0))!=0)return r;
		if((r=llcc_write(llcc,LLCC_TRP_ATTR2(slice->slice_id),attr2))!=0)return r;
	}else{
		attr0=(slice->res_ways&LLCC_ATTR0_RES_MASK)|(slice->bonus_ways<<LLCC_ATTR0_BONUS_SHIFT);
		if((r=llcc_write(llcc,LLCC_TRP_ATTR0(slice->slice_id),attr0))!=0)return r;
	}
	if(slice->slice_id>=32U)return ERANGE;
	bit=BIT(slice->slice_id);
	if(!config->skip_llcc_cfg){
		if((r=llcc_update(llcc,LLCC_SCID_DIS_CAP_ALLOC,bit,llcc_bool_bit(slice->dis_cap_alloc,slice->slice_id)))!=0)return r;
		if(llcc->version<LLCC_VERSION_4_1&&(r=llcc_update(llcc,LLCC_PCB_ACT,bit,llcc_bool_bit(slice->retain_on_pc,slice->slice_id)))!=0)return r;
	}
	if(llcc->version>=LLCC_VERSION_2_0&&(r=llcc_update(llcc,LLCC_WRITE_SCID,bit,llcc_bool_bit(slice->write_scid_en,slice->slice_id)))!=0)return r;
	if(
		llcc->version>=LLCC_VERSION_2_1&&
		(r=llcc_update(llcc,LLCC_WRITE_SCID_CACHEABLE,bit,llcc_bool_bit(slice->write_scid_cacheable_en,slice->slice_id)))!=0
	)return r;
	if(llcc->version>=LLCC_VERSION_4_1){
		static const size_t registers[]={
			LLCC_ALGO_STALE,LLCC_ALGO_STALE_CAP,LLCC_ALGO_MRU_UNCAP,
			LLCC_ALGO_MRU_ROLLOVER,LLCC_ALGO_ALLOC_ONEWAY,
			LLCC_ALGO_OVCAP,LLCC_ALGO_OVCAP_PRIO,LLCC_ALGO_VICT_PRIO,
		};
		const bool values[]={slice->stale_en,slice->stale_cap_en,
			slice->mru_uncap_en,slice->mru_rollover,slice->alloc_oneway_en,
			slice->ovcap_en,slice->ovcap_prio,slice->vict_prio};
		for(unsigned i=0;i<ARRAY_SIZE(registers);i++)
			if((r=llcc_update(llcc,registers[i],bit,llcc_bool_bit(values[i],slice->slice_id)))!=0)return r;
	}
	return 0;
}

static u32 llcc_field(u32 mask,unsigned shift,u32 value){
	return (value<<shift)&mask;
}

static int llcc_program_v6(qcom_llcc*llcc,const llcc_slice_config*slice){
	const u32*offset=llcc->config->reg_offset;
	u32 attr2,attr3,slice_bit=slice->slice_id%32U;
	size_t bank=(slice->slice_id/32U)*4U;
	size_t slice_offset;
	u32 bit=BIT(slice_bit);
	int r;
		if((size_t)slice->slice_id>SIZE_MAX/64U)return EOVERFLOW;
	slice_offset=(size_t)slice->slice_id*64U;
	attr2=slice->cache_mode|
		llcc_field(LLCC_ATTR2_PROBE_MASK,4,slice->probe_target_ways)|
		llcc_field(LLCC_ATTR2_FIXED_MASK,8,slice->fixed_size)|
		llcc_field(LLCC_ATTR2_PRIORITY_MASK,LLCC_ATTR2_PRIORITY_SHIFT,slice->priority);
	if(slice->parent_slice_id&&slice->fixed_size)
		attr2|=llcc_field(LLCC_ATTR2_PARENT_MASK,LLCC_ATTR2_PARENT_SHIFT,slice->parent_slice_id)|LLCC_ATTR2_GROUP;
	if((r=llcc_capacity_units(llcc,slice,&attr3))!=0)return r;
	if((r=llcc_write(llcc,offset[LLCC_TRP_ATTR0_CFG]+slice_offset,slice->res_ways))!=0)return r;
	if((r=llcc_write(llcc,offset[LLCC_TRP_ATTR1_CFG]+slice_offset,slice->bonus_ways))!=0)return r;
	if((r=llcc_write(llcc,offset[LLCC_TRP_ATTR2_CFG]+slice_offset,attr2))!=0)return r;
	if((r=llcc_write(llcc,offset[LLCC_TRP_ATTR3_CFG]+slice_offset,attr3))!=0)return r;
	{
		const size_t registers[]={
			offset[LLCC_TRP_WRS_EN]+bank,offset[LLCC_TRP_WRS_CACHEABLE_EN]+bank,
			offset[LLCC_TRP_ALGO_STALE_EN]+bank,
			offset[LLCC_TRP_ALGO_STALE_CAP_EN]+bank,
			offset[LLCC_TRP_ALGO_MRU0]+bank,offset[LLCC_TRP_ALGO_MRU1]+bank,
			offset[LLCC_TRP_ALGO_ALLOC0]+bank,
			offset[LLCC_TRP_ALGO_ALLOC1]+bank,
			offset[LLCC_TRP_ALGO_ALLOC2]+bank,
			offset[LLCC_TRP_ALGO_ALLOC3]+bank,
		};
		const bool values[]={slice->write_scid_en,
			slice->write_scid_cacheable_en,slice->stale_en,
			slice->stale_cap_en,slice->mru_uncap_en,slice->mru_rollover,
			slice->alloc_oneway_en,slice->ovcap_en,slice->ovcap_prio,
			slice->vict_prio};
		for(unsigned i=0;i<ARRAY_SIZE(registers);i++)
			if((r=llcc_update(llcc,registers[i],bit,values[i]?bit:0))!=0)return r;
	}
	return 0;
}

static int llcc_program(qcom_llcc*llcc){
	int r;
	for(size_t i=0;i<llcc->num_slices;i++){
		if(llcc->version>=LLCC_VERSION_6_0)
			r=llcc_program_v6(llcc,&llcc->slices[i]);
		else r=llcc_program_legacy(llcc,&llcc->slices[i]);
		if(!r&&llcc->slices[i].activate_on_init){
			r=llcc_update_activation(llcc,llcc->descs[i].slice_id,LLCC_ACTIVATE,LLCC_DEACTIVATE);
			if(!r)llcc->descs[i].refcount=1;
		}
		if(r){
			while(i)if(llcc->descs[--i].refcount){
				if(llcc_update_activation(llcc,llcc->descs[i].slice_id,LLCC_DEACTIVATE,LLCC_ACTIVATE)==0)
					llcc->descs[i].refcount=0;
			}
			return r;
		}
	}
	return 0;
}

static int llcc_select_config(
	device*dev,const qcom_sct_config*configs,const qcom_llcc_config**result
){
	uint8_t index=0;
	int r;
	if(unlikely(!configs||!result||configs->num_config<=0))return EINVAL;
	r=nvmem_cell_read_u8(dev,"multi-chan-ddr",&index);
	if(r==ENOENT||r==ENODEV||r==ENOTSUP){
		if(configs->num_config>1)return EINVAL;
		index=0;
		r=0;
	}
	if(r)return r;
	if(index>=(unsigned)configs->num_config)return ERANGE;
	*result=&configs->llcc_config[index];
	return 0;
}

static int llcc_init_downstream_regions(qcom_llcc*llcc,device*dev,u32*result){
	fdt tree=of_node_get_fdt(&dev->of);
	const fdt32_t*bank_offsets,*broadcast_property;
	of_node parent_node;
	device_mem*window;
	uint64_t physical,window_size;
	u32 banks,broadcast_offset;
	int parent,bank_bytes,broadcast_bytes,r;
	if(unlikely(!tree||!result))return EINVAL;
	if((parent=of_parent_offset(tree,dev->of.node))<0)return ENOENT;
	bank_offsets=fdt_getprop(tree,parent,"qcom,llcc-banks-off",&bank_bytes);
	if(!bank_offsets)return bank_bytes==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	broadcast_property=fdt_getprop(tree,parent,"qcom,llcc-broadcast-off",&broadcast_bytes);
	if(!broadcast_property)return broadcast_bytes==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(
		bank_bytes<=0||bank_bytes%(int)sizeof(*bank_offsets)||
		broadcast_bytes!=(int)sizeof(*broadcast_property)
	)return EINVAL;
	banks=(u32)(bank_bytes/(int)sizeof(*bank_offsets));
	if(!banks||banks>QCOM_LLCC_MAX_BANKS)return ERANGE;
	broadcast_offset=fdt32_to_cpu(*broadcast_property);
	parent_node=(of_node){
		.fdt=dev->of.fdt,
		.node=parent,
	};
	if((r=of_address_to_resource(&parent_node,0,&physical,&window_size))!=0)return r;
	if(!window_size||physical>UINTN_MAX||window_size>UINTN_MAX)return ERANGE;
	for(window=dev->res;window;window=window->next)
		if(window->real==physical&&window->length>=window_size)break;
	if(!window&&!(window=device_mem_add(dev,(uintptr_t)physical,(uintn_t)window_size)))
		return errno?:ENOMEM;
	if(
		broadcast_offset>window->length||
		sizeof(u32)>window->length-broadcast_offset
	)return ERANGE;
	for(u32 i=0;i<banks;i++){
		u32 offset=fdt32_to_cpu(bank_offsets[i]);
		u32 next=i+1U<banks?fdt32_to_cpu(bank_offsets[i+1U]):broadcast_offset;
		if(
			offset>=next||next>window->length||
			sizeof(u32)>next-offset
		)return ERANGE;
		llcc->banks[i]=(llcc_mmio_region){
			.base=(uint8_t*)(uintptr_t)window->base+offset,
			.size=next-offset,
		};
	}
	llcc->broadcast=(llcc_mmio_region){
		.base=(uint8_t*)(uintptr_t)window->base+broadcast_offset,
		.size=window->length-broadcast_offset,
	};
	*result=banks;
	return 0;
}

static int llcc_init_direct_regions(qcom_llcc*llcc,device*dev,u32*result){
	device_mem*bank0,*resource;
	u32 banks;
	if(unlikely(!llcc||!dev||!result))return EINVAL;
	bank0=llcc_resource(dev,0);
	if(unlikely(!bank0||!bank0->base||bank0->length<sizeof(u32)))return ENODEV;
	if(llcc->config->num_banks)banks=llcc->config->num_banks;
	else{
		size_t offset=llcc->config->reg_offset[LLCC_COMMON_STATUS0];
		if(offset>bank0->length||sizeof(u32)>bank0->length-offset)return ERANGE;
		banks=(mmio_read32((uint8_t*)(uintptr_t)bank0->base+offset)&
			LLCC_BANK_COUNT_MASK)>>LLCC_BANK_COUNT_SHIFT;
	}
	if(!banks||banks>QCOM_LLCC_MAX_BANKS)return ERANGE;
	for(u32 i=0;i<banks;i++){
		resource=llcc_resource(dev,i);
		if(unlikely(!resource||!resource->base||resource->length<sizeof(u32)))return ENODEV;
		llcc->banks[i]=(llcc_mmio_region){
			.base=(uint8_t*)(uintptr_t)resource->base,
			.size=resource->length,
		};
	}
	if(llcc->config->no_broadcast_register)llcc->broadcast=llcc->banks[0];
	else{
		resource=llcc_resource(dev,banks);
		if(unlikely(!resource||!resource->base||resource->length<sizeof(u32)))return ENODEV;
		llcc->broadcast=(llcc_mmio_region){
			.base=(uint8_t*)(uintptr_t)resource->base,
			.size=resource->length,
		};
	}
	*result=banks;
	return 0;
}

int llcc_probe(device *dev)
{
	qcom_llcc *llcc = dev ? dev->data : NULL;
	llcc_firmware_slices firmware = { 0 };
	const qcom_sct_config *configs;
	device_mem *resource;
	size_t desc_bytes;
	u32 banks;
	bool loaded = false;
	int r;

	if (unlikely(!dev || !llcc || !dev->of.match))
		return EINVAL;
	memzero(llcc->banks, sizeof(llcc->banks));
	memzero(&llcc->broadcast, sizeof(llcc->broadcast));
	memzero(&llcc->broadcast_and, sizeof(llcc->broadcast_and));
	llcc->edac = NULL;
	llcc->registered = false;
	llcc->removing = false;
	llcc->firmware_slices = NULL;
	configs = dev->of.match->data;
	r = llcc_select_config(dev, configs, &llcc->config);
	if (r)
		return r;
	if (!llcc->config || !llcc->config->reg_offset)
		return EINVAL;
	if (!llcc->config->firmware_sct &&
	    (!llcc->config->sct_data || llcc->config->size <= 0))
		return EINVAL;
	r = llcc_init_downstream_regions(llcc, dev, &banks);
	if (r == ENOENT)
		r = llcc_init_direct_regions(llcc, dev, &banks);
	if (r)
		return r;
	llcc->dev = dev;
	llcc->num_banks = banks;
	r = llcc_read(llcc, llcc->config->reg_offset[LLCC_COMMON_HW_INFO], &llcc->version);
	if (r)
		return r;
	resource = NULL;
	if (llcc->version >= LLCC_VERSION_4_1 && !llcc->config->no_broadcast_register)
		resource = llcc_resource(dev, banks + 1U);
	if (resource) {
		if (unlikely(!resource->base || resource->length < 4))
			return ENODEV;
		llcc->broadcast_and.base = (uint8_t *)(uintptr_t)resource->base;
		llcc->broadcast_and.size = resource->length;
	}
	if (llcc->config->firmware_sct) {
		r = llcc_firmware_sct_load(dev, &firmware);
		if (r)
			return r;
		llcc->slices = firmware.slices;
		llcc->num_slices = firmware.count;
		llcc->firmware_slices = firmware.slices;
		loaded = true;
	} else {
		llcc->slices = llcc->config->sct_data;
		llcc->num_slices = (size_t)llcc->config->size;
	}
	if (!llcc->slices && llcc->num_slices) {
		r = EINVAL;
		goto fail;
	}
	if (llcc->num_slices > SIZE_MAX / sizeof(*llcc->descs)) {
		r = EOVERFLOW;
		goto fail;
	}
	desc_bytes = llcc->num_slices * sizeof(*llcc->descs);
	if (desc_bytes) {
		llcc->descs = zalloc(desc_bytes);
		if (unlikely(!llcc->descs)) {
			r = ENOMEM;
			goto fail;
		}
	}
	for (size_t i = 0; i < llcc->num_slices; i++) {
		llcc->descs[i].slice_id = llcc->slices[i].slice_id;
		llcc->descs[i].slice_size = llcc->slices[i].max_cap;
		if (loaded && firmware.active_on_boot && firmware.active_on_boot[i])
			llcc->descs[i].refcount = 1;
	}
	free(firmware.active_on_boot);
	firmware.active_on_boot = NULL;
	mutex_init(&llcc->lock, "qcom-llcc");
	spinlock_lock(&llcc_registry_lock);
	if (llcc_active) {
		spinlock_unlock(&llcc_registry_lock);
		free(llcc->descs);
		llcc->descs = NULL;
		r = EBUSY;
		goto fail;
	}
	llcc_active = llcc;
	spinlock_unlock(&llcc_registry_lock);
	if (!llcc->config->firmware_sct) {
		r = llcc_program(llcc);
		if (r) {
			spinlock_lock(&llcc_registry_lock);
			if (llcc_active == llcc)
				llcc_active = NULL;
			spinlock_unlock(&llcc_registry_lock);
			free(llcc->descs);
			llcc->descs = NULL;
			goto fail;
		}
	}
	spinlock_lock(&llcc_registry_lock);
	llcc->registered = true;
	spinlock_unlock(&llcc_registry_lock);
	if (!llcc->config->no_edac) {
		r = qcom_llcc_edac_register(dev, llcc->banks, llcc->num_banks,
					    &llcc->broadcast, llcc->config->edac_reg_offset,
					    llcc->config->irq_configured, &llcc->edac);
		if (r)
			dev_warn(dev, "LLCC EDAC is unavailable: %s", strerror(r));
	}
	dev_info(dev, "LLCC v%u.%u with %u banks and %zu slices",
		 llcc->version >> 24, (llcc->version >> 16) & 0xff, banks, llcc->num_slices);
	return 0;

fail:
	free(firmware.active_on_boot);
	if (llcc->config && llcc->config->firmware_sct) {
		free(llcc->firmware_slices);
		llcc->firmware_slices = NULL;
		llcc->slices = NULL;
		llcc->num_slices = 0;
	}
	return r;
}

int llcc_remove(device *dev)
{
	qcom_llcc *llcc = dev ? dev->data : NULL;
	int r;

	if (unlikely(!llcc))
		return EINVAL;
	r = mutex_lock(&llcc->lock);
	if (r)
		return r;
	spinlock_lock(&llcc_registry_lock);
	llcc->removing=true;
	if(llcc_active==llcc)llcc_active=NULL;
	llcc->registered=false;
	spinlock_unlock(&llcc_registry_lock);
	mutex_unlock(&llcc->lock);
	qcom_llcc_edac_unregister(llcc->edac);
	llcc->edac=NULL;
	free(llcc->firmware_slices);
	llcc->firmware_slices = NULL;
	/* Descriptors remain valid for clients that still hold a handle. */
	return 0;
}
