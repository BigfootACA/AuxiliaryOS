/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm IP Accelerator platform and downstream SMMU context setup.
 */

#define TAG "qcom-ipa"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>

#define IPA_SDM845_HW_VERSION 0x0dU
#define IPA_V55_HW_VERSION 0x18U
#define IPA_SDM845_CORE_RATE 75000000ULL
#define IPA_V55_CORE_RATE 120000000ULL
#define IPA_DOWNSTREAM_WRAPPER_SIZE 0x34000U
#define IPA_DOWNSTREAM_REG_OFFSET 0x40000U
#define IPA_REGISTER_SIZE 0x7000U
#define IPA_SHARED_SIZE 0x2000U
#define GSI_MIN_REGISTER_SIZE 0x2c000U

#define IPA_SDM845_VERSION_OFFSET 0x34U
#define IPA_SDM845_QSB_MAX_WRITES_OFFSET 0x74U
#define IPA_SDM845_QSB_MAX_READS_OFFSET 0x78U
#define IPA_SDM845_BCR_OFFSET 0x1d0U
#define IPA_SDM845_COUNTER_CFG_OFFSET 0x1f0U
#define IPA_SDM845_IDLE_INDICATION_CFG_OFFSET 0x220U

#define IPA_SDM845_BCR 0x3bU
#define IPA_SDM845_QSB_MAX_WRITES 0x48U
#define IPA_SDM845_QSB_MAX_READS 0xc8U
#define IPA_SDM845_COUNTER_CFG 0xf0U
#define IPA_SDM845_IDLE_DEBOUNCE 0x100U

#define IPA_V55_COMP_HW_VERSION_OFFSET 0x40U
#define IPA_V55_VERSION_OFFSET 0x44U
#define IPA_V55_COMP_CFG_OFFSET 0x48U
#define IPA_V55_QSB_MAX_WRITES_OFFSET 0x70U
#define IPA_V55_QSB_MAX_READS_OFFSET 0x74U
#define IPA_V55_IDLE_INDICATION_CFG_OFFSET 0x4a8U

#define IPA_V55_COMP_CFG_MULTI_INORDER 0x180U
#define IPA_V55_QSB_MAX_WRITES 0x00U
#define IPA_V55_QSB_MAX_READS 0x8cU
#define IPA_V55_IDLE_DEBOUNCE 0x100U
#define IPA_V55_HW_MAJOR(value) ((value)>>28)
#define IPA_V55_HW_MINOR(value) (((value)>>16)&0xfffU)

typedef struct ipa_profile{
	bool downstream_wrapper;
}ipa_profile;

typedef struct ipa_hw{
	device*dev;
	clk*core_clock;
	uint8_t*ipa_base;
	uint8_t*shared_base;
	uint8_t*gsi_base;
	size_t ipa_size;
	size_t shared_size;
	size_t gsi_size;
	uint32_t version;
	uint32_t hardware_version;
	bool clock_enabled;
	bool configured;
}ipa_hw;

typedef struct ipa_smmu_profile{
	const char*name;
	bool require_iova_range;
}ipa_smmu_profile;

typedef struct ipa_smmu_mapping{
	uint64_t iova;
	size_t size;
}ipa_smmu_mapping;

typedef struct ipa_smmu_context{
	device*dev;
	const ipa_smmu_profile*profile;
	ipa_smmu_mapping*mappings;
	unsigned mapping_count;
	uint64_t iova_start;
	uint64_t iova_size;
}ipa_smmu_context;

static const ipa_smmu_profile ipa_smmu_ap_profile={.name="AP",.require_iova_range=true};
static const ipa_smmu_profile ipa_smmu_wlan_profile={.name="WLAN"};
static const ipa_smmu_profile ipa_smmu_uc_profile={.name="uC",.require_iova_range=true};
static const ipa_profile ipa_downstream_profile={.downstream_wrapper=true};
static const ipa_profile ipa_mainline_profile={.downstream_wrapper=false};

static int ipa_clock_profile(uint32_t version,const char**name,uint64_t*rate){
	if(!name||!rate)return EINVAL;
	if(version==IPA_V55_HW_VERSION){
		*name="core_clk";
		*rate=IPA_V55_CORE_RATE;
		return 0;
	}
	if(version!=IPA_SDM845_HW_VERSION)return ENOTSUP;
	*name="ipa";
	*rate=IPA_SDM845_CORE_RATE;
	return 0;
}

static device_mem*ipa_find_containing_resource(device*dev,uint64_t real,size_t size,uint32_t*offset){
	if(unlikely(!offset))return NULL;
	for(device_mem*resource=dev?dev->res:NULL;resource;resource=resource->next){
		if(unlikely(real<resource->real))continue;
		uint64_t delta=real-resource->real;
		if(delta>resource->length||size>resource->length-delta)continue;
		*offset=(uint32_t)delta;
		return resource;
	}
	return NULL;
}

static int ipa_get_resources(device*dev,const ipa_profile*profile,ipa_hw*ipa){
	device_mem*first,*second,*third,*registers;
	uint32_t offset=0,register_offset=IPA_DOWNSTREAM_REG_OFFSET;
	uint64_t register_real;
	if(unlikely(!dev||!profile||!ipa||!(first=dev->res)||!(second=first->next)))return EINVAL;
	if(profile->downstream_wrapper){
		if(first->length<IPA_DOWNSTREAM_WRAPPER_SIZE||second->length<GSI_MIN_REGISTER_SIZE)return ERANGE;
		(void)of_read_u32(&dev->of,"qcom,ipa-cfg-offset",&register_offset);
		if(register_offset&3U)return EINVAL;
		register_real=(uint64_t)first->real+register_offset;
		if(register_real<first->real)return EOVERFLOW;
		if((registers=ipa_find_containing_resource(dev,register_real,IPA_REGISTER_SIZE+IPA_SHARED_SIZE,&offset)))
			ipa->ipa_base=(uint8_t*)(uintptr_t)registers->base+offset;
		else{
			registers=device_mem_add(dev,(uintptr_t)register_real,IPA_REGISTER_SIZE+IPA_SHARED_SIZE);
			if(!registers)return errno?:ENOMEM;
			ipa->ipa_base=(uint8_t*)(uintptr_t)registers->base;
		}
		ipa->shared_base=ipa->ipa_base+IPA_REGISTER_SIZE;
		ipa->gsi_base=(uint8_t*)(uintptr_t)second->base;
		ipa->ipa_size=IPA_REGISTER_SIZE;
		ipa->shared_size=IPA_SHARED_SIZE;
		ipa->gsi_size=(size_t)second->length;
		return 0;
	}
	if(!(third=second->next)||first->length<IPA_REGISTER_SIZE||second->length<IPA_SHARED_SIZE||third->length<GSI_MIN_REGISTER_SIZE)
		return ERANGE;
	ipa->ipa_base=(uint8_t*)(uintptr_t)first->base;
	ipa->shared_base=(uint8_t*)(uintptr_t)second->base;
	ipa->gsi_base=(uint8_t*)(uintptr_t)third->base;
	ipa->ipa_size=(size_t)first->length;
	ipa->shared_size=(size_t)second->length;
	ipa->gsi_size=(size_t)third->length;
	return 0;
}

static int ipa_enable_power(device*dev,const ipa_profile*profile,ipa_hw*ipa){
	const char*name;
	uint64_t rate;
	int r;
	if((r=ipa_clock_profile(ipa->version,&name,&rate)))return r;
	if(profile->downstream_wrapper){
		fdt tree=of_node_get_fdt(&dev->of);
		int length;
		if(tree&&fdt_getprop(tree,dev->of.node,"clocks",&length))
			ipa->core_clock=clk_get(dev,name);
		else ipa->core_clock=clk_get_by_name(dev,name);
	}else ipa->core_clock=clk_get(dev,"core");
	if(!ipa->core_clock){
		r=errno?:EPROBE_DEFER;
		if(profile->downstream_wrapper&&r==ENOENT)r=EPROBE_DEFER;
		return r;
	}
	r=clk_set_rate(ipa->core_clock,rate);
	if(r&&r!=ENOTSUP)goto fail;
	if((r=clk_prepare_enable(ipa->core_clock))!=0)goto fail;
	ipa->clock_enabled=true;
	return 0;
fail:
	clk_put(ipa->core_clock);
	ipa->core_clock=NULL;
	return r;
}

static int ipa_configure_sdm845(ipa_hw*ipa){
	uint32_t version;
	if(unlikely(!ipa||!ipa->clock_enabled||!ipa->ipa_base||ipa->ipa_size<IPA_REGISTER_SIZE))return EINVAL;
	version=mmio_read32(ipa->ipa_base+IPA_SDM845_VERSION_OFFSET);
	if(!version||version==UINT32_MAX)return ENODEV;
	mmio_write32(ipa->ipa_base+IPA_SDM845_BCR_OFFSET,IPA_SDM845_BCR);
	mmio_write32(ipa->ipa_base+IPA_SDM845_QSB_MAX_WRITES_OFFSET,IPA_SDM845_QSB_MAX_WRITES);
	mmio_write32(ipa->ipa_base+IPA_SDM845_QSB_MAX_READS_OFFSET,IPA_SDM845_QSB_MAX_READS);
	mmio_write32(ipa->ipa_base+IPA_SDM845_COUNTER_CFG_OFFSET,IPA_SDM845_COUNTER_CFG);
	mmio_write32(ipa->ipa_base+IPA_SDM845_IDLE_INDICATION_CFG_OFFSET,IPA_SDM845_IDLE_DEBOUNCE);
	if(mmio_read32(ipa->ipa_base+IPA_SDM845_BCR_OFFSET)!=IPA_SDM845_BCR)return EIO;
	ipa->hardware_version=version;
	ipa->configured=true;
	return 0;
}

static int ipa_configure_v55(ipa_hw*ipa){
	uint32_t revision,ipa_revision,value;
	if(unlikely(!ipa||!ipa->clock_enabled||!ipa->ipa_base||ipa->ipa_size<IPA_REGISTER_SIZE))return EINVAL;
	revision=mmio_read32(ipa->ipa_base+IPA_V55_COMP_HW_VERSION_OFFSET);
	ipa_revision=mmio_read32(ipa->ipa_base+IPA_V55_VERSION_OFFSET);
	if(!revision||revision==UINT32_MAX||!ipa_revision||ipa_revision==UINT32_MAX)return ENODEV;
	if(IPA_V55_HW_MAJOR(revision)!=5U||IPA_V55_HW_MINOR(revision)!=5U)return ENOTSUP;
	value=mmio_read32(ipa->ipa_base+IPA_V55_COMP_CFG_OFFSET);
	mmio_write32(ipa->ipa_base+IPA_V55_COMP_CFG_OFFSET,value|IPA_V55_COMP_CFG_MULTI_INORDER);
	mmio_write32(ipa->ipa_base+IPA_V55_QSB_MAX_WRITES_OFFSET,IPA_V55_QSB_MAX_WRITES);
	mmio_write32(ipa->ipa_base+IPA_V55_QSB_MAX_READS_OFFSET,IPA_V55_QSB_MAX_READS);
	mmio_write32(ipa->ipa_base+IPA_V55_IDLE_INDICATION_CFG_OFFSET,IPA_V55_IDLE_DEBOUNCE);
	if(
		(mmio_read32(ipa->ipa_base+IPA_V55_COMP_CFG_OFFSET)&IPA_V55_COMP_CFG_MULTI_INORDER)!=
			IPA_V55_COMP_CFG_MULTI_INORDER||
		(mmio_read32(ipa->ipa_base+IPA_V55_QSB_MAX_WRITES_OFFSET)&0xffU)!=
			IPA_V55_QSB_MAX_WRITES||
		(mmio_read32(ipa->ipa_base+IPA_V55_QSB_MAX_READS_OFFSET)&0xffU)!=
			IPA_V55_QSB_MAX_READS
	)return EIO;
	ipa->hardware_version=revision;
	ipa->configured=true;
	return 0;
}

static int ipa_configure(ipa_hw*ipa){
	switch(ipa->version){
		case IPA_SDM845_HW_VERSION:return ipa_configure_sdm845(ipa);
		case IPA_V55_HW_VERSION:return ipa_configure_v55(ipa);
		default:return ENOTSUP;
	}
}

#ifdef CONFIG_FULL_SELFTEST
int ipa_test_clock_profile(uint32_t version,const char**name,uint64_t*rate){
	return ipa_clock_profile(version,name,rate);
}

int ipa_test_enable_power(device *dev, uint32_t version, bool downstream, clk_hw **selected)
{
	ipa_hw ipa = {.version = version};
	ipa_profile profile = {.downstream_wrapper = downstream};
	int r = ipa_enable_power(dev, &profile, &ipa);

	if (!r) {
		if (selected)
			*selected = ipa.core_clock->hw;
		clk_disable_unprepare(ipa.core_clock);
		clk_put(ipa.core_clock);
	}
	return r;
}
#endif

#ifdef CONFIG_FULL_SELFTEST
int ipa_test_configure(uint32_t version,void*registers,size_t size,
	uint32_t*hardware_version
){
	ipa_hw ipa={
		.version=version,
		.ipa_base=registers,
		.ipa_size=size,
		.clock_enabled=true,
	};
	int r=ipa_configure(&ipa);
	if(hardware_version)*hardware_version=ipa.hardware_version;
	return r;
}
#endif

static int ipa_probe(device*dev){
	ipa_hw*ipa;
	const ipa_profile*profile;
	fdt tree;
	uint32_t version;
	int r;
	if(
		unlikely(
			!dev||!(ipa=dev->data)||!dev->of.match||
			!(profile=dev->of.match->data)
		)
	)return EINVAL;
	if(profile->downstream_wrapper){
		if(of_read_u32(&dev->of,"qcom,ipa-hw-ver",&version)!=0)return EINVAL;
	}else version=IPA_SDM845_HW_VERSION;
	if(version!=IPA_SDM845_HW_VERSION&&version!=IPA_V55_HW_VERSION)return ENOTSUP;
	memzero(ipa,sizeof(*ipa));
	ipa->dev=dev;
	ipa->version=version;
	if((r=ipa_enable_power(dev,profile,ipa))!=0)return r;
	if((r=ipa_get_resources(dev,profile,ipa))!=0)goto fail;
	if((r=ipa_configure(ipa))!=0)goto fail;
	tree=of_node_get_fdt(&dev->of);
	if(tree&&fdt_getprop(tree,dev->of.node,"qcom,use-64-bit-dma-mask",NULL))
		if((r=dma_set_mask_and_coherent(dev,UINT64_MAX))!=0)goto fail;
	dev_info(dev,"Qualcomm IPA %s configured (revision %#x)",
		version==IPA_V55_HW_VERSION?"5.5":"3.5.1",ipa->hardware_version);
	return 0;
fail:
	if(ipa->clock_enabled)clk_disable_unprepare(ipa->core_clock);
	clk_put(ipa->core_clock);
	memzero(ipa,sizeof(*ipa));
	return r;
}

static int ipa_remove(device*dev){
	ipa_hw*ipa=dev?dev->data:NULL;
	if(unlikely(!ipa))return EINVAL;
	if(ipa->clock_enabled)clk_disable_unprepare(ipa->core_clock);
	clk_put(ipa->core_clock);
	memzero(ipa,sizeof(*ipa));
	return 0;
}

static int ipa_smmu_read_range(ipa_smmu_context *context)
{
	const char *property = "qcom,iova-mapping";
	of_node parent;
	uint64_t start = 0, size = 0;
	uint32_t cell;
	int count = of_count_u32(&context->dev->of, property);
	int pool = of_count_u32(&context->dev->of, "qcom,iommu-dma-addr-pool");
	int address_cells = 1, size_cells = 1;

	if (count != -FDT_ERR_NOTFOUND && pool != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (count == -FDT_ERR_NOTFOUND) {
		if (pool == -FDT_ERR_NOTFOUND)
			return context->profile->require_iova_range ? EINVAL : 0;
		property = "qcom,iommu-dma-addr-pool";
		count = pool;
		if (of_get_parent(&context->dev->of, &parent))
			return EINVAL;
		address_cells = of_get_address_cells(&parent);
		size_cells = of_get_size_cells(&parent);
	}
	if (address_cells < 1 || address_cells > 2 || size_cells < 1 || size_cells > 2 ||
	    count != address_cells + size_cells)
		return EINVAL;
	for (int index = 0; index < count; index++) {
		if (of_read_u32_index(&context->dev->of, property, index, &cell))
			return EINVAL;
		if (index < address_cells)
			start = (start << 32) | cell;
		else
			size = (size << 32) | cell;
	}
	if (!size || start > UINT64_MAX - (size - 1) ||
	    (pool == -FDT_ERR_NOTFOUND && start > UINT32_MAX - size))
		return EINVAL;
	context->iova_start = start;
	context->iova_size = size;
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
int ipa_test_smmu_range(device *dev, bool required, uint64_t *start, uint64_t *size)
{
	ipa_smmu_profile profile = {.require_iova_range = required};
	ipa_smmu_context context = {.dev = dev, .profile = &profile};
	int r = ipa_smmu_read_range(&context);

	if (!r) {
		*start = context.iova_start;
		*size = context.iova_size;
	}
	return r;
}
#endif

static int ipa_smmu_page_mapping(
	uint32_t raw_iova,uint32_t raw_paddr,uint32_t raw_size,
	uint64_t*iova,uint64_t*paddr,size_t*size
){
	uint64_t offset=raw_paddr&(PAGE_SIZE-1U);
	uint64_t total;
	if(unlikely(!raw_size||!iova||!paddr||!size))return EINVAL;
	if((raw_iova&(PAGE_SIZE-1U))!=offset)return EINVAL;
	total=(uint64_t)raw_size+offset;
	if(total>SIZE_MAX||total>UINT64_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	*iova=(uint64_t)raw_iova-offset;
	*paddr=(uint64_t)raw_paddr-offset;
	*size=(size_t)((total+(PAGE_SIZE-1U))&~(PAGE_SIZE-1U));
	return 0;
}

static void ipa_smmu_unmap_all(ipa_smmu_context*context){
	while(context&&context->mapping_count){
		ipa_smmu_mapping*mapping=&context->mappings[context->mapping_count-1U];
		if(iommu_unmap_device(context->dev,mapping->iova,mapping->size)!=mapping->size)
			dev_error(context->dev,"failed to unmap %s context IOVA 0x%"FMT_H64,context->profile->name,mapping->iova);
		context->mapping_count--;
	}
	free(context?context->mappings:NULL);
	if(context)context->mappings=NULL;
}

static int ipa_smmu_map_additional(ipa_smmu_context*context){
	uint32_t raw_iova,raw_paddr,raw_size;
	int count,r;
	count=of_count_u32(&context->dev->of,"qcom,additional-mapping");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<=0||count%3)return EINVAL;
	if((size_t)(count/3)>SIZE_MAX/sizeof(*context->mappings))return EOVERFLOW;
	context->mappings=zalloc((size_t)(count/3)*sizeof(*context->mappings));
	if(unlikely(!context->mappings))return ENOMEM;
	for(int index=0;index<count;index+=3){
		uint64_t iova,paddr;
		size_t size;
		if(
			of_read_u32_index(&context->dev->of,"qcom,additional-mapping",index,&raw_iova)!=0||
			of_read_u32_index(&context->dev->of,"qcom,additional-mapping",index+1,&raw_paddr)!=0||
			of_read_u32_index(&context->dev->of,"qcom,additional-mapping",index+2,&raw_size)!=0
		){
			r=EINVAL;
			goto fail;
		}
		if((r=ipa_smmu_page_mapping(raw_iova,raw_paddr,raw_size,&iova,&paddr,&size))!=0)goto fail;
		if((r=iommu_map_device(context->dev,iova,paddr,size,IOMMU_READ|IOMMU_WRITE))!=0)goto fail;
		context->mappings[context->mapping_count++]=(ipa_smmu_mapping){.iova=iova,.size=size};
	}
	return 0;
fail:
	ipa_smmu_unmap_all(context);
	return r;
}

static int ipa_smmu_probe(device*dev){
	ipa_smmu_context*context;
	const ipa_smmu_profile*profile;
	int r;
	if(unlikely(!dev||!(context=dev->data)||!dev->of.match||!(profile=dev->of.match->data)))return EINVAL;
	memzero(context,sizeof(*context));
	context->dev=dev,context->profile=profile;
	if(!iommu_device_is_attached(dev))return ENODEV;
	if((r=dma_set_mask_and_coherent(dev,UINT64_MAX))!=0)return r;
	if((r=ipa_smmu_read_range(context))!=0)return r;
	if((r=ipa_smmu_map_additional(context))!=0)return r;
	dev_info(
		dev,"Qualcomm IPA %s SMMU context ready%s",
		profile->name,context->iova_size?" with private IOVA range":""
	);
	return 0;
}

static int ipa_smmu_remove(device*dev){
	ipa_smmu_context*context=dev?dev->data:NULL;
	if(unlikely(!context))return EINVAL;
	ipa_smmu_unmap_all(context);
	memzero(context,sizeof(*context));
	return 0;
}

static const of_match ipa_of_match[]={
	{"qcom,ipa",&ipa_downstream_profile},
	{"qcom,sdm845-ipa",&ipa_mainline_profile},
	{NULL,NULL},
};

static const of_match ipa_smmu_of_match[]={
	{"qcom,ipa-smmu-ap-cb",&ipa_smmu_ap_profile},
	{"qcom,ipa-smmu-wlan-cb",&ipa_smmu_wlan_profile},
	{"qcom,ipa-smmu-uc-cb",&ipa_smmu_uc_profile},
	{NULL,NULL},
};

static driver ipa_driver={
	.id="qcom-ipa",
	.name="Qualcomm IP Accelerator",
	.type=DRIVER_NET,
	.data_size=sizeof(ipa_hw),
	.of=(of_match*)ipa_of_match,
	.features={.mmio=true,.irq=true},
	.probe=ipa_probe,
	.remove=ipa_remove,
};

static driver ipa_smmu_driver={
	.id="qcom-ipa-smmu",
	.name="Qualcomm IPA SMMU context bank",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(ipa_smmu_context),
	.of=(of_match*)ipa_smmu_of_match,
	.probe=ipa_smmu_probe,
	.remove=ipa_smmu_remove,
};

REGISTER_DRIVER(ipa_driver);
REGISTER_DRIVER(ipa_smmu_driver);
