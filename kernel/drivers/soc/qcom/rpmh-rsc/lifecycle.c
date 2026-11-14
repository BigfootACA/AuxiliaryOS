/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm RPMh RSC driver lifecycle. */

#define TAG "qcom-rpmh-rsc"
#include"rpmh-rsc.h"
#include<kernel/core/of.h>

/*
 * Downstream bindings put the DRV parameters in a drv@N child and the TCS
 * layout in its channel@0; an RSC may have several. after is the drv@N
 * found last, -1 to start; ENOENT when there is no further one.
 */
static int rpmh_rsc_find_drv(rpmh_rsc*rsc,int after){
	fdt tree=of_node_get_fdt(&rsc->dev->of);
	int drv,channel;
	rsc->drv=rsc->channel=rsc->dev->of;
	if(!tree)return EINVAL;
	if(fdt_getprop(tree,rsc->dev->of.node,"qcom,drv-id",NULL))return after<0?0:ENOENT;
	fdt_for_each_subnode(drv,tree,rsc->dev->of.node){
		if(drv<=after||!fdt_getprop(tree,drv,"qcom,drv-id",NULL))continue;
		if((channel=of_subnode_offset(tree,drv,"channel@0"))<0)return EINVAL;
		rsc->drv=(of_node){.fdt=rsc->dev->of.fdt,.node=drv};
		rsc->channel=(of_node){.fdt=rsc->dev->of.fdt,.node=channel};
		return 0;
	}
	return after<0?EINVAL:ENOENT;
}

static int rpmh_rsc_register_drv(rpmh_rsc*rsc){
	device*dev=rsc->dev;
	device_mem*resource,*tcs_resource;
	uint32_t value,tcs_offset,distance=0;
	char resource_name[16];
	bool legacy;
	if(of_read_u32(&rsc->drv,"qcom,drv-id",&value)!=0||value>5U)
		RET(EINVAL);
	rsc->driver_id=(uint8_t)value;
	/* Display and camera RSCs pack their TCSes tighter, as downstream reads from qcom,tcs-distance. */
	if(!of_read_u32(&rsc->drv,"qcom,tcs-distance",&distance)&&(!distance||distance>UINT16_MAX||distance&3U))RET(EINVAL);
	legacy=of_is_compatible(&dev->of,"qcom,tcs-drv");
	if(legacy){
		resource=dev->res;
		if(!resource||!(tcs_resource=resource->next))RET(ENODEV);
		rsc->tcs_base=(uint8_t*)(uintptr_t)tcs_resource->base;
		rsc->tcs_size=tcs_resource->length;
	}else{
		snprintf(resource_name,sizeof(resource_name),"drv-%u",value);
		if(!(resource=rpmh_resource_by_name(dev,resource_name))){
			dev_err(dev,"no %s register resource",resource_name);
			RET(ENODEV);
		}
		if(of_read_u32(&rsc->drv,"qcom,tcs-offset",&tcs_offset)!=0)RET(EINVAL);
		if(tcs_offset>=resource->length)RET(ERANGE);
		rsc->tcs_base=(uint8_t*)(uintptr_t)(resource->base+tcs_offset);
		rsc->tcs_size=resource->length-tcs_offset;
	}
	rsc->base=(uint8_t*)(uintptr_t)resource->base;
	rsc->size=resource->length;
	if(rsc->size<0x10U||rsc->tcs_size<sizeof(uint32_t))RET(ERANGE);
	rsc->tcs_stride=(uint16_t)distance;
	spinlock_init(&rsc->lock);
	return rpmh_register_controller(rsc);
}

static int rpmh_rsc_start_drv(rpmh_rsc*rsc){
	uint32_t id=rpmh_read(rsc,RPMH_DRV_ID);
	int r;
	memzero(rsc->groups,sizeof(rsc->groups));
	rsc->total_tcs=0;
	rsc->major=(id>>16)&0xffU;
	rsc->minor=(id>>8)&0xffU;
	rsc->registers=rsc->major>=3?&rpmh_layout_v3:&rpmh_layout_v2;
	if(!rsc->tcs_stride)rsc->tcs_stride=rsc->registers->tcs_stride;
	if((r=rpmh_parse_tcs_config(rsc))!=0){
		dev_err(rsc->dev,"invalid TCS configuration for drv %u: %s",
			rsc->driver_id,strerror(r));
		return r;
	}
	/* Completion is polled, so keep hardware IRQ delivery masked. Status and
	* command completion bits remain observable without a CPU interrupt. */
	if((r=rpmh_tcs_checked_write(rsc,rsc->registers->irq_enable,0))!=0)return r;
	dev_info(rsc->dev,"Qualcomm RPMh RSC v%u.%u, drv %u, %u TCSes",
		rsc->major,rsc->minor,rsc->driver_id,rsc->total_tcs);
	return 0;
}

static int rpmh_rsc_release_siblings(rpmh_rsc*rsc){
	int r;
	while(rsc->sibling){
		rpmh_rsc*sibling=rsc->sibling;
		if(sibling->registered&&(r=rpmh_unregister_controller(sibling))!=0)return r;
		rsc->sibling=sibling->sibling;
		free(sibling);
	}
	return 0;
}

static void rpmh_rsc_release_clocks(rpmh_rsc*rsc){
	while(rsc->clock_count){
		clk*clock=rsc->clocks[--rsc->clock_count];
		clk_disable_unprepare(clock);
		clk_put(clock);
	}
}

/* A display or camera RSC sits behind its clock controller's AHB clock: on before any register is read. */
static int rpmh_rsc_enable_clocks(rpmh_rsc*rsc){
	int count=of_count_phandle_with_args(&rsc->dev->of,"clocks","#clock-cells"),r;
	if(count<0)return of_read_bool(&rsc->dev->of,"clocks")?-count:0;
	if(!count)return 0;
	if((unsigned)count>RPMH_MAX_CLOCKS)return E2BIG;
	for(unsigned i=0;i<(unsigned)count;i++){
		clk*clock=clk_get_index(rsc->dev,i);
		if(!clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=clk_prepare_enable(clock))!=0){
			clk_put(clock);
			goto fail;
		}
		rsc->clocks[rsc->clock_count++]=clock;
	}
	return 0;
fail:
	rpmh_rsc_release_clocks(rsc);
	return r;
}

int rpmh_rsc_start(rpmh_rsc*rsc){
	rpmh_rsc*owner;
	int r;
	if(!rsc)return EINVAL;
	owner=rsc->owner;
	if(!owner)return 0;
	if(__atomic_load_n(&owner->started,__ATOMIC_ACQUIRE))return 0;
	if((r=mutex_lock(&owner->startup_lock))!=0)return r;
	if(owner->started){r=0;goto done;}
	if((r=rpmh_rsc_enable_clocks(owner))!=0)goto done;
	for(rpmh_rsc*drv=owner;drv;drv=drv->sibling)
		if((r=rpmh_rsc_start_drv(drv))!=0)goto fail;
	__atomic_store_n(&owner->started,true,__ATOMIC_RELEASE);
	goto done;
fail:
	rpmh_rsc_release_clocks(owner);
done:
	mutex_unlock(&owner->startup_lock);
	return r;
}

static int rpmh_rsc_probe(device*dev){
	rpmh_rsc*rsc,*last;
	int r,cleanup;
	if(unlikely(!dev||(rsc=dev->data)==NULL))RET(EINVAL);
	*rsc=(rpmh_rsc){.dev=dev,.owner=rsc};
	mutex_init(&rsc->startup_lock,"rpmh-rsc-startup");
	if((r=rpmh_rsc_find_drv(rsc,-1))!=0)RET(r);
	if((r=rpmh_rsc_register_drv(rsc))!=0)return r;
	/* Every further drv@N is a controller of its own for the clients below it. */
	for(last=rsc;;last=last->sibling){
		rpmh_rsc*next=zalloc(sizeof(*next));
		if(!next){
			r=ENOMEM;
			break;
		}
		next->dev=dev;
		next->owner=rsc;
		r=rpmh_rsc_find_drv(next,last->drv.node);
		if(!r)r=rpmh_rsc_register_drv(next);
		if(r){
			free(next);
			break;
		}
		last->sibling=next;
	}
	if(r==ENOENT){
		int count=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
		if(count>0)return 0;
		if(count<0&&of_read_bool(&dev->of,"clocks"))r=-count;
		else r=rpmh_rsc_start(rsc);
		if(!r)return 0;
	}
	if((cleanup=rpmh_rsc_release_siblings(rsc))!=0)return cleanup;
	if((cleanup=rpmh_unregister_controller(rsc))!=0)return cleanup;
	rpmh_rsc_release_clocks(rsc);
	return r;
}

static int rpmh_rsc_remove(device*dev){
	rpmh_rsc*rsc=dev?dev->data:NULL;
	int r;
	if(!rsc)return EINVAL;
	if((r=mutex_lock(&rsc->startup_lock))!=0)return r;
	if((r=rpmh_rsc_release_siblings(rsc))!=0)goto done;
	if((r=rpmh_unregister_controller(rsc))!=0)goto done;
	rpmh_rsc_release_clocks(rsc);
done:
	mutex_unlock(&rsc->startup_lock);
	return r;
}

static const of_match rpmh_rsc_of_match[]={
	{"qcom,rpmh-rsc",NULL},
	{"qcom,sdm845-rpmh-apps-rsc",NULL},
	{"qcom,tcs-drv",NULL},
	{NULL,NULL},
};

static driver rpmh_rsc_driver={
	.id="qcom-rpmh-rsc",
	.name="Qualcomm RPMh RSC",
	.type=DRIVER_BUS,
	.data_size=sizeof(rpmh_rsc),
	.probe=rpmh_rsc_probe,
	.remove=rpmh_rsc_remove,
	.of=(of_match*)rpmh_rsc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rpmh_rsc_driver);
