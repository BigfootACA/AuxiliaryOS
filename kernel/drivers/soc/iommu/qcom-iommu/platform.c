// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu"
#include<defines.h>
#include<kernel/core/initdata.h>
#include"qcom-iommu.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

#define QCOM_IOMMU_INTR_SEL_NS 0x2000U

static iommu_domain*qcom_iommu_domain_alloc(iommu_provider*provider,device*consumer){
	(void)provider;
	(void)consumer;
	errno=ENOTSUP;
	return NULL;
}

static void qcom_iommu_domain_free(iommu_domain*domain){(void)domain;}

static int qcom_iommu_attach(
	iommu_domain*domain,device*consumer,const iommu_fwspec*specs,unsigned count
){
	(void)domain;
	(void)consumer;
	(void)specs;
	(void)count;
	return ENOTSUP;
}

static int qcom_iommu_detach(iommu_domain*domain,device*consumer){
	(void)domain;
	(void)consumer;
	return ENOTSUP;
}

static int qcom_iommu_map(
	iommu_domain*domain,uint64_t iova,uint64_t physical,size_t size,unsigned prot
){
	(void)domain;
	(void)iova;
	(void)physical;
	(void)size;
	(void)prot;
	return ENOTSUP;
}

static size_t qcom_iommu_unmap(iommu_domain*domain,uint64_t iova,size_t size){
	(void)domain;
	(void)iova;
	(void)size;
	return 0;
}

static const iommu_ops qcom_iommu_ops={
	.domain_alloc=qcom_iommu_domain_alloc,
	.domain_free=qcom_iommu_domain_free,
	.attach_dev=qcom_iommu_attach,
	.detach_dev=qcom_iommu_detach,
	.map=qcom_iommu_map,
	.unmap=qcom_iommu_unmap,
};

int qcom_iommu_asid_from_reg(
	uint32_t offset,bool has_override,uint32_t override,uint32_t*asid
){
	uint32_t value;
	if(!asid)return EINVAL;
	if(!has_override&&offset%QCOM_IOMMU_CTX_STRIDE)return EINVAL;
	value=has_override?override:offset/QCOM_IOMMU_CTX_STRIDE;
	if(value>=QCOM_IOMMU_MAX_ASID)return ERANGE;
	*asid=value;
	return 0;
}

int qcom_iommu_context_asid(of_node*node,uint32_t*asid){
	const fdt32_t*reg,*override;
	fdt tree;
	uint32_t offset,asid_override=0;
	bool has_override=false;
	int length,override_length,r;
	if(!node||!asid||!(tree=of_node_get_fdt(node)))return EINVAL;
	reg=fdt_getprop(tree,node->node,"reg",&length);
	if(!reg)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(length!=(int)(2U*sizeof(*reg)))return EINVAL;
	offset=fdt32_to_cpu(reg[0]);
	override=fdt_getprop(tree,node->node,"qcom,ctx-asid",&override_length);
	if(override){
		if(override_length!=(int)sizeof(*override))return EINVAL;
		has_override=true;
		asid_override=fdt32_to_cpu(*override);
	}else if(override_length!=-FDT_ERR_NOTFOUND)return EINVAL;
	r=qcom_iommu_asid_from_reg(offset,has_override,asid_override,asid);
	return r;
}

int qcom_iommu_context_resource(
	of_node*node,uint32_t*asid,uint64_t*base,uint64_t*size
){
	uint32_t local_asid;
	uint64_t local_base,local_size;
	int r;
	if(!node)return EINVAL;
	if((r=qcom_iommu_context_asid(node,&local_asid))!=0)return r;
	if((r=of_address_to_resource(node,0,&local_base,&local_size))!=0)return r;
	if(!local_size||local_base>PHY_ADDR_MAX||local_size-1U>PHY_ADDR_MAX-local_base)
		return ERANGE;
	if(asid)*asid=local_asid;
	if(base)*base=local_base;
	if(size)*size=local_size;
	return 0;
}

int qcom_iommu_context_security(
	const char*compatible,bool*needs_secure_setup,bool*secured_context
){
	bool secure,secured;
	if(!compatible||!needs_secure_setup||!secured_context)return EINVAL;
	if(!strcmp(compatible,"qcom,msm-iommu-v1-ns")||
		!strcmp(compatible,"qcom,msm-iommu-v2-ns"))secure=false,secured=false;
	else if(!strcmp(compatible,"qcom,msm-iommu-v1-sec"))secure=true,secured=false;
	else if(!strcmp(compatible,"qcom,msm-iommu-v2-sec"))secure=true,secured=true;
	else return ENODEV;
	*needs_secure_setup=secure;
	*secured_context=secured;
	return 0;
}

int qcom_iommu_context_slot_add(qcom_iommu_hw*hw,qcom_iommu_ctx*ctx){
	if(!hw||!ctx||ctx->asid>=QCOM_IOMMU_MAX_ASID)return EINVAL;
	if(hw->contexts[ctx->asid])return EEXIST;
	hw->contexts[ctx->asid]=ctx;
	hw->context_count++;
	if(ctx->asid>hw->max_asid)hw->max_asid=ctx->asid;
	if(ctx->needs_secure_setup)hw->has_secure_context=true;
	return 0;
}

int qcom_iommu_validate_shared_irq(
	const qcom_iommu_hw*hw,unsigned irq,irq_type type
){
	if(!hw)return EINVAL;
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++){
		const qcom_iommu_ctx*ctx=hw->contexts[i];
		if(ctx&&ctx->irq==irq&&ctx->irq_type!=type)return EINVAL;
	}
	return 0;
}

static int qcom_iommu_clock_get(
	void*arg,device*dev,const char*name,bool required,clk**out
){
	int r;
	(void)arg;
	if(!out)return EINVAL;
	*out=NULL;
	errno=0;
	*out=required?clk_get(dev,name):clk_get_optional(dev,name);
	if(*out)return 0;
	r=errno?:EPROBE_DEFER;
	if(required&&(r==ENOENT||r==ENODEV||r==ENOTSUP))return EPROBE_DEFER;
	if(!required&&(r==ENOENT||r==ENODEV||r==ENOTSUP))return 0;
	return r;
}

static int qcom_iommu_clock_enable(void*arg,clk*clock){
	(void)arg;
	return clk_prepare_enable(clock);
}

static void qcom_iommu_clock_disable(void*arg,clk*clock){
	(void)arg;
	clk_disable_unprepare(clock);
}

static void qcom_iommu_clock_put(void*arg,clk*clock){
	(void)arg;
	clk_put(clock);
}

static const qcom_iommu_clock_ops qcom_clock_ops={
	.get=qcom_iommu_clock_get,
	.enable=qcom_iommu_clock_enable,
	.disable=qcom_iommu_clock_disable,
	.put=qcom_iommu_clock_put,
};

void qcom_iommu_release_clocks(
	qcom_iommu_hw*hw,const qcom_iommu_clock_ops*ops,void*arg
){
	if(!hw||!ops||!ops->disable||!ops->put)return;
	while(hw->clock_count){
		clk*clock=hw->clocks[--hw->clock_count];
		hw->clocks[hw->clock_count]=NULL;
		ops->disable(arg,clock);
		ops->put(arg,clock);
	}
}

int qcom_iommu_prepare_clocks(
	qcom_iommu_hw*hw,device*dev,const qcom_iommu_clock_ops*ops,void*arg
){
	static const char*const names[]={"iface","bus","tbu"};
	int r;
	if(!hw||!dev||!ops||!ops->get||!ops->enable||!ops->disable||!ops->put)
		return EINVAL;
	if(hw->clock_count)return EBUSY;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		clk*clock=NULL;
		r=ops->get(arg,dev,names[i],i<2,&clock);
		if(r)goto fail;
		if(!clock){
			if(i<2){r=EPROBE_DEFER;goto fail;}
			continue;
		}
		if((r=ops->enable(arg,clock))!=0){
			ops->put(arg,clock);
			goto fail;
		}
		hw->clocks[hw->clock_count++]=clock;
	}
	return 0;
	fail:
	qcom_iommu_release_clocks(hw,ops,arg);
	return r;
}

int qcom_iommu_publish_provider(qcom_iommu_hw*hw){
	if(!hw||!hw->dev||!hw->context_count)return EINVAL;
	if(!hw->contexts_ready||
		(hw->has_secure_context&&!hw->secure_ready))return EPROBE_DEFER;
	return iommu_provider_register(&hw->provider);
}

static const driver qcom_iommu_context_resource_driver={
	.id="qcom-iommu-context-resource",
	.name="Qualcomm IOMMU context resource",
	.type=DRIVER_NONE,
	.features={.mmio=true},
};

static int qcom_iommu_context_add(qcom_iommu_hw*hw,of_node*node){
	qcom_iommu_ctx*ctx;
	uint32_t asid;
	uint64_t physical,size;
	const char*compatible;
	int length,r;
	fdt tree=of_node_get_fdt(node);
	bool secure,secured;
	compatible=fdt_getprop(tree,node->node,"compatible",&length);
	if(!compatible)return EINVAL;
	if((r=qcom_iommu_context_security(
		compatible,&secure,&secured
	))!=0){
		return r;
	}
	if((r=qcom_iommu_context_resource(node,&asid,&physical,&size))!=0)return r;
	if(hw->contexts[asid])return EEXIST;
	if(!(ctx=zalloc(sizeof(*ctx))))return ENOMEM;
	ctx->hw=hw;
	ctx->node=*node;
	ctx->asid=asid;
	ctx->needs_secure_setup=secure;
	ctx->secured_context=secured;
	ctx->resource.driver=&qcom_iommu_context_resource_driver;
	ctx->resource.parent=hw->dev;
	spinlock_init(&ctx->resource.lock);
	spinlock_init(&ctx->resource.tx_lock);
	if((r=device_fill_of_node_physical(&ctx->resource,node))!=0)goto fail;
	if(!ctx->resource.res||ctx->resource.res->real!=physical||
		ctx->resource.res->length!=size||size>SIZE_MAX||
		size<QCOM_IOMMU_CTX_FSR+sizeof(uint32_t)){
		r=EINVAL;
		goto fail;
	}
	ctx->base=(uint8_t*)(uintptr_t)ctx->resource.res->base;
	ctx->size=(size_t)ctx->resource.res->length;
	if((r=of_irq_get(node,0,&ctx->irq,&ctx->irq_type))!=0)goto fail;
	if(ctx->irq==IRQ_SPURIOUS){r=EINVAL;goto fail;}
	if((r=qcom_iommu_validate_shared_irq(hw,ctx->irq,ctx->irq_type))!=0)goto fail;
	if((r=qcom_iommu_context_slot_add(hw,ctx))!=0)goto fail;
	return 0;
	fail:
	device_mem_free_all(&ctx->resource);
	free(ctx);
	return r;
}

static int qcom_iommu_discover_contexts(qcom_iommu_hw*hw){
	fdt tree;
	int child;
	if(!hw||!hw->dev||(tree=of_node_get_fdt(&hw->dev->of))==NULL)return EINVAL;
	child=fdt_first_subnode(tree,hw->dev->of.node);
	while(child>=0){
		of_node node={.fdt=hw->dev->of.fdt,.node=child};
		int r=0;
		if(fdt_is_enabled(tree,child)&&(
			of_is_compatible(&node,"qcom,msm-iommu-v1-ns")||
			of_is_compatible(&node,"qcom,msm-iommu-v1-sec")||
			of_is_compatible(&node,"qcom,msm-iommu-v2-ns")||
			of_is_compatible(&node,"qcom,msm-iommu-v2-sec")
		))r=qcom_iommu_context_add(hw,&node);
		if(r)return r;
		child=fdt_next_subnode(tree,child);
	}
	if(!hw->context_count)return ENODEV;
	return 0;
}

static bool qcom_iommu_fault_irq(unsigned irq,void*arg){
	qcom_iommu_ctx*ctx=arg;
	uint32_t status;
	(void)irq;
	if(!ctx||!ctx->base||ctx->secured_context)return false;
	status=mmio_read32(ctx->base+QCOM_IOMMU_CTX_FSR);
	if(!status)return false;
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_FSR,status);
	dev_err(ctx->hw->dev,"context %u fault status %#x",ctx->asid,status);
	return true;
}

static void qcom_iommu_release_irqs(qcom_iommu_hw*hw){
	if(!hw)return;
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++){
		qcom_iommu_ctx*ctx=hw->contexts[i];
		if(!ctx||!ctx->irq_registered)continue;
		(void)irq_unregister_handler(ctx->irq,qcom_iommu_fault_irq,ctx);
		ctx->irq_registered=false;
	}
}

static int qcom_iommu_setup_irqs(qcom_iommu_hw*hw){
	int r;
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++){
		qcom_iommu_ctx*ctx=hw->contexts[i];
		bool duplicate=false;
		if(!ctx)continue;
		if(!ctx->secured_context){
			uint32_t status=mmio_read32(ctx->base+QCOM_IOMMU_CTX_FSR);
			if(status)mmio_write32(ctx->base+QCOM_IOMMU_CTX_FSR,status);
		}
		if((r=irq_register(ctx->irq,qcom_iommu_fault_irq,ctx,"qcom-iommu"))!=0)
			goto fail;
		ctx->irq_registered=true;
		for(unsigned j=0;j<i;j++){
			qcom_iommu_ctx*previous=hw->contexts[j];
			if(previous&&previous->irq==ctx->irq){duplicate=true;break;}
		}
		if(!duplicate&&(r=irq_set_type(ctx->irq,ctx->irq_type))!=0)goto fail;
	}
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++){
		qcom_iommu_ctx*ctx=hw->contexts[i];
		bool duplicate=false;
		if(!ctx)continue;
		for(unsigned j=0;j<i;j++){
			qcom_iommu_ctx*previous=hw->contexts[j];
			if(previous&&previous->irq==ctx->irq){duplicate=true;break;}
		}
		if(!duplicate)irq_enable(ctx->irq);
	}
	return 0;
	fail:
	qcom_iommu_release_irqs(hw);
	return r;
}

static void qcom_iommu_release_contexts(qcom_iommu_hw*hw){
	if(!hw)return;
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++)if(hw->contexts[i]){
		qcom_iommu_ctx*ctx=hw->contexts[i];
		device_mem_free_all(&ctx->resource);
		free(ctx);
		hw->contexts[i]=NULL;
	}
	hw->context_count=0;
	hw->max_asid=0;
	hw->contexts_ready=false;
	hw->has_secure_context=false;
	hw->secure_ready=false;
}

static int qcom_iommu_read_u32(of_node*node,const char*name,uint32_t*out){
	const fdt32_t*prop;
	int length;
	fdt tree;
	if(!node||!name||!out||!(tree=of_node_get_fdt(node)))return EINVAL;
	prop=fdt_getprop(tree,node->node,name,&length);
	if(!prop)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(length!=(int)sizeof(*prop))return EINVAL;
	*out=fdt32_to_cpu(*prop);
	return 0;
}

static int qcom_iommu_probe(device*dev){
	qcom_iommu_hw*hw;
	uint32_t cells;
	int r;
	if(!dev||!(hw=dev->data)||!dev->of.match)return EINVAL;
	memzero(hw,sizeof(*hw));
	hw->dev=dev;
	mutex_init(&hw->lock,"qcom-iommu");
	if((r=qcom_iommu_read_u32(&dev->of,"#iommu-cells",&cells))!=0||cells!=1)
		return r?:EINVAL;
	if((r=qcom_iommu_read_u32(&dev->of,"qcom,iommu-secure-id",&hw->secure_id))!=0)
		return r==ENOENT?ENODEV:r;
	if(dev->res){
		if(dev->res->length>SIZE_MAX)return EOVERFLOW;
		hw->base=(uint8_t*)(uintptr_t)dev->res->base;
		hw->size=(size_t)dev->res->length;
	}
	if((r=qcom_iommu_prepare_clocks(hw,dev,&qcom_clock_ops,NULL))!=0)goto fail;
	if((r=qcom_iommu_discover_contexts(hw))!=0)goto fail;
	hw->contexts_ready=true;
	if(hw->has_secure_context){
		if((r=qcom_iommu_secure_init(dev))!=0)goto fail;
		hw->secure_ready=true;
	}
	if((r=qcom_iommu_setup_irqs(hw))!=0)goto fail;
	hw->provider=(iommu_provider){
		.dev=dev,
		.ops=&qcom_iommu_ops,
		.iommu_cells=1,
		.private=hw,
	};
	if((r=qcom_iommu_publish_provider(hw))!=0)goto fail;
	if(hw->base&&hw->size>=QCOM_IOMMU_INTR_SEL_NS+sizeof(uint32_t))
		mmio_write32(hw->base+QCOM_IOMMU_INTR_SEL_NS,UINT32_MAX);
	dev_info(dev,"Qualcomm legacy IOMMU with %u context banks",hw->context_count);
	return 0;
	fail:
	qcom_iommu_release_irqs(hw);
	qcom_iommu_release_contexts(hw);
	qcom_iommu_release_clocks(hw,&qcom_clock_ops,NULL);
	return r;
}

static int qcom_iommu_remove(device*dev){
	qcom_iommu_hw*hw;
	int r;
	if(!dev||!(hw=dev->data))return EINVAL;
	if(hw->provider.registered&&(r=iommu_provider_unregister(&hw->provider))!=0)
		return r;
	qcom_iommu_release_irqs(hw);
	qcom_iommu_release_contexts(hw);
	qcom_iommu_release_clocks(hw,&qcom_clock_ops,NULL);
	hw->dev=NULL;
	hw->base=NULL;
	hw->size=0;
	return 0;
}

static of_match qcom_iommu_matches[]={
	{"qcom,msm8916-iommu",NULL},
	{"qcom,msm8917-iommu",NULL},
	{"qcom,msm8937-iommu",NULL},
	{"qcom,msm8953-iommu",NULL},
	{"qcom,msm8976-iommu",NULL},
	{"qcom,msm-iommu-v1",NULL},
	{"qcom,msm-iommu-v2",NULL},
	{NULL,NULL},
};

static driver qcom_iommu_driver={
	.id="qcom-iommu",
	.name="Qualcomm legacy IOMMU",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_iommu_hw),
	.of=qcom_iommu_matches,
	.features={.mmio=true,.translatable=true,.irq=true},
	.probe=qcom_iommu_probe,
	.remove=qcom_iommu_remove,
};

REGISTER_DRIVER(qcom_iommu_driver);
