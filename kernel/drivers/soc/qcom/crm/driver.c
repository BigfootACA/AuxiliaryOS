// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-crm"
#include "internal.h"

static device_mem*resource(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	int index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	device_mem*mem=dev->res;
	if(index<0)return NULL;
	while(mem&&index--)mem=mem->next;
	return mem;
}

static uint32_t io_read(void*data,bool common,unsigned offset){
	struct qcom_crm*crm=data;
	return mmio_read32((common?crm->common:crm->base)+offset);
}

static void io_write(void*data,unsigned offset,uint32_t value){
	struct qcom_crm*crm=data;
	mmio_write32(crm->base+offset,value);
}

static uintn_t io_map(void*data,uint64_t base,size_t size){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	(void)data;
	if(!size||base>UINTN_MAX||size-1>UINTN_MAX-base){errno=EOVERFLOW;return 0;}
	return mm_map_kernel_phy_mem((uintn_t)base,size,MEM_MMIO,flags);
}

static int io_unmap(void*data,uintn_t address,size_t size){
	(void)data;
	return mm_unmap_virt(address,size);
}

static int crm_release(struct qcom_crm*crm){
	int r;
	if((r=qcom_crm_unpublish(crm)))return r;
	if((r=qcom_cesta_unregister(crm)))return r;
	if((r=qcom_crm_quiesce(crm)))return r;
	qcom_crm_destroy(crm);
	if(crm->xo){
		if((r=clk_disable_unprepare_checked(crm->xo)))return r;
		clk_put(crm->xo);
		crm->xo=NULL;
	}
	return 0;
}

static int crm_probe(device*dev){
	struct qcom_crm*crm=dev?dev->data:NULL;
	device_mem*base,*common;
	const fdt32_t*ids;
	const char*name;
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	uint32_t mask=0;
	int length,r;
	if(!crm||!tree||!dev->of.match)return EINVAL;
	memzero(crm,sizeof(*crm));
	crm->dev=dev;
	crm->layout=dev->of.match->data;
	name=fdt_stringlist_get(tree,dev->of.node,"label",0,&length);
	if(!name||length<=0||length>=(int)sizeof(crm->name))return EINVAL;
	strlcpy(crm->name,name,sizeof(crm->name));
	base=resource(dev,"base");
	common=resource(dev,"common");
	if(!base||!common||!base->base||!common->base||
		base->length>SIZE_MAX||common->length>SIZE_MAX)return ENODEV;
	crm->base=(void*)(uintptr_t)base->base;
	crm->common=(void*)(uintptr_t)common->base;
	crm->base_size=base->length;
	crm->common_size=common->length;
	crm->io=(struct qcom_crm_io){.read=io_read,.write=io_write,.map=io_map,.unmap=io_unmap,.data=crm};
	ids=fdt_getprop(tree,dev->of.node,"qcom,hw-drv-ids",&length);
	if(!ids||length<=0||length%4)return EINVAL;
	for(int i=0;i<length/4;i++){
		unsigned id=fdt32_to_cpu(ids[i]);
		if(id>=QCOM_CRM_MAX_DRVS||mask&BIT(id))return EINVAL;
		mask|=BIT(id);
	}
	crm->xo=clk_get_optional(dev,NULL);
	if(!crm->xo&&errno)return errno;
	if(crm->xo&&(r=clk_prepare_enable(crm->xo)))goto fail;
	if((r=qcom_crm_init(crm,mask)))goto fail;
	if((r=qcom_cesta_register(crm)))goto fail;
	if((r=qcom_crm_publish(crm)))goto fail;
	dev_info(dev,"CRM HW provider ready: %u DRVs, %u performance resources, %u BW nodes, %u states",
		crm->num_hw,crm->num_perf,crm->num_bw,crm->num_states);
	return 0;
fail:
	if(crm_release(crm)){
		dev->remove_pending=true;
		dev->remove_detach_only=false;
	}
	return r;
}

static int crm_remove(device*dev){
	return dev&&dev->data?crm_release(dev->data):EINVAL;
}

static of_match crm_matches[]={
	{"qcom,pcie-crm-v2",&qcom_crm_pcie_v2},
	{NULL,NULL},
};

static driver crm_driver={
	.id="qcom-crm",.name="Qualcomm CESTA Resource Manager",.type=DRIVER_GENERIC,
	.data_size=sizeof(struct qcom_crm),.of=crm_matches,.features={.mmio=true,.translatable=true},
	.probe=crm_probe,.remove=crm_remove,
};
REGISTER_DRIVER(crm_driver);
