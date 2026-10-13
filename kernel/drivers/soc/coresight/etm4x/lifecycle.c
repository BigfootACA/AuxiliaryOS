/* SPDX-License-Identifier: GPL-2.0-only */

#include"etm4x.h"

static int etm4_source_disable(coresight_device*csdev){
	coresight_etm4*etm=coresight_get_private(csdev);
	int r=0;
	if(unlikely(!etm))return EINVAL;
	spinlock_lock(&etm->lock);
	if(etm->faulted){
		spinlock_unlock(&etm->lock);
		return EIO;
	}
	if(!etm->enable_refs){
		spinlock_unlock(&etm->lock);
		return EINVAL;
	}
	if(--etm->enable_refs==0&&(r=etm4_run_on_cpu(etm,false))!=0)
		etm->enable_refs++;
	spinlock_unlock(&etm->lock);
	return r;
}

static const coresight_ops etm4_ops={
	.source_enable=etm4_source_enable,
	.source_disable=etm4_source_disable,
};

static int etm4_find_cpu(device*dev,cpu**result){
	of_phandle_args target;
	fdt tree;
	int r;
	if((r=of_parse_phandle_with_fixed_args(&dev->of,"cpu",0,0,&target))!=0)return r;
	tree=of_node_get_fdt(&target.node);
	for(size_t index=0;index<ARRAY_SIZE(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(processor&&of_node_get_fdt(&processor->of)==tree&&
		processor->of.node==target.node.node){
		*result=processor;
		return 0;
	}
	}
	return EPROBE_DEFER;
}

static int etm4_probe(device*dev){
	const coresight_etm4_match*match;
	coresight_etm4*etm;
	coresight_desc desc;
	int trace_id,r;
	if(unlikely(!dev||!(etm=dev->data)||!dev->of.match||
	!(match=dev->of.match->data)))return EINVAL;
	memzero(etm,sizeof(*etm));
	etm->dev=dev,etm->access=match->access;
	spinlock_init(&etm->lock);
	if((r=etm4_find_cpu(dev,&etm->processor))!=0)return r;
	if(etm->access==ETM4_ACCESS_MMIO){
		if((r=amba_device_init(&etm->amba,dev,etm4_ids,ARRAY_SIZE(etm4_ids)))!=0)return r;
		etm->amba_ready=true;
		etm->skip_power_up=etm4_property(dev,"qcom,skip-power-up");
		etm4_unlock(etm);
		etm4_write(etm,TRCOSLAR,0);
		etm->idr3=etm4_read(etm,TRCIDR3);
		etm4_lock(etm);
		coresight_disclaim(etm->amba.base);
		etm->identified=true;
	}else etm->skip_power_up=true;
	trace_id=coresight_trace_id_get();
	if(trace_id<0||trace_id>0x6f){
		r=trace_id<0?-trace_id:ERANGE;
		goto fail;
	}
	etm->trace_id=(unsigned)trace_id,etm->trace_id_ready=true;
	desc=(coresight_desc){
		.dev=dev,
		.amba=etm->access==ETM4_ACCESS_MMIO?&etm->amba:NULL,
		.type=CORESIGHT_DEV_SOURCE,
		.ops=&etm4_ops,
		.private=etm,
	};
	if(!(etm->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(etm->access==ETM4_ACCESS_MMIO)
		(void)amba_device_power_put(&etm->amba);
	dev_info(dev,"%s cpu %u trace ID %#x",etm->access==ETM4_ACCESS_ETE?"ETE":"ETM4",(unsigned)etm->processor->index,etm->trace_id);
	return 0;

	fail:
	if(etm->trace_id_ready){
		coresight_trace_id_put(etm->trace_id);
		etm->trace_id_ready=false;
	}
	if(etm->amba_ready){
		(void)amba_device_cleanup(&etm->amba);
		etm->amba_ready=false;
	}
	return r;
}

static int etm4_remove(device*dev){
	coresight_etm4*etm=dev?dev->data:NULL;
	etm4_work_request*request;
	int r;
	if(unlikely(!etm))return EINVAL;
	if(etm->processor&&etm->processor->index<ETM4_CPU_COUNT){
		spinlock_lock(&etm4_work_lock);
		request=&etm4_work[etm->processor->index];
		if(request->pending&&request->etm==etm&&!request->done){
			spinlock_unlock(&etm4_work_lock);
			return EBUSY;
		}
		if(request->pending&&request->etm==etm)
			memzero(request,sizeof(*request));
		spinlock_unlock(&etm4_work_lock);
	}
	if(etm->csdev){
		if((r=coresight_unregister(etm->csdev))!=0)return r;
		etm->csdev=NULL;
	}
	if(etm->amba_ready){
		if((r=amba_device_cleanup(&etm->amba))!=0)return r;
		etm->amba_ready=false;
	}
	if(etm->trace_id_ready){
		coresight_trace_id_put(etm->trace_id);
		etm->trace_id_ready=false;
	}
	return 0;
}

static const coresight_etm4_match etm4_mmio={.access=ETM4_ACCESS_MMIO};
static const coresight_etm4_match etm4_sysreg={.access=ETM4_ACCESS_SYSREG};
static const coresight_etm4_match ete_sysreg={.access=ETM4_ACCESS_ETE};
static of_match etm4_matches[]={
	{.compatible="arm,coresight-etm4x",.data=&etm4_mmio},
	{.compatible="arm,coresight-etm4x-sysreg",.data=&etm4_sysreg},
	{.compatible="arm,embedded-trace-extension",.data=&ete_sysreg},
	{NULL,NULL},
};

static driver coresight_etm4_driver={
	.id="coresight-etm4x",
	.name="Arm CoreSight ETMv4",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_etm4),
	.of=etm4_matches,
	.probe=etm4_probe,
	.remove=etm4_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_etm4_driver);
