/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm Limits Management Hardware, adapted from Linux qcom/lmh.c. */

#define TAG "qcom-lmh"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/sensors/thermal.h>
#include<kernel/power/regulator.h>

#define LMH_NODE_DCVS                    0x44435653U
#define LMH_CLUSTER0_NODE_ID             0x6370302dU
#define LMH_CLUSTER1_NODE_ID             0x6370312dU

#define LMH_SUB_FN_THERMAL               0x54484d4cU
#define LMH_SUB_FN_CRNT                  0x43524e54U
#define LMH_SUB_FN_REL                   0x52454c00U
#define LMH_SUB_FN_BCL                   0x42434c00U

#define LMH_ALGO_MODE_ENABLE             0x454e424cU
#define LMH_TH_HI_THRESHOLD              0x48494748U
#define LMH_TH_LOW_THRESHOLD             0x4c4f5700U
#define LMH_TH_ARM_THRESHOLD             0x41524d00U

#define LMH_REG_DCVS_INTR_CLR            0x08U
#define LMH_DCVS_INTR_ALL                0xffU
#define LMH_PROFILE_ENABLED              1U
#define LMH_IRQ_COUNT                    1U

typedef struct qcom_lmh_match_data{
	bool enable_algorithms;
}qcom_lmh_match_data;

typedef struct qcom_lmh{
	device*dev;
	thermal_device thermal;
	uint32_t arm_threshold;
	regulator*sense;
	bool sense_enabled;
	regulator*refs[2];
	bool refs_enabled[2];
	uint8_t*base;
	irq_chip chip;
	irq_domain*domain;
	irq_data*parent_data;
	unsigned parent_irq;
	irq_type parent_type;
	uint32_t node_id;
	unsigned enabled_algorithms;
	bool profile_enabled;
}qcom_lmh;

static const uint32_t qcom_lmh_algorithms[]={
	LMH_SUB_FN_CRNT,LMH_SUB_FN_REL,LMH_SUB_FN_BCL,LMH_SUB_FN_THERMAL,
};

static void qcom_lmh_irq_enable(irq_data*data){
	qcom_lmh*lmh=data?data->chip_data:NULL;
	irq_data*parent=data?data->parent_data:NULL;
	if(unlikely(!lmh||!parent))return;
	mmio_write32(lmh->base+LMH_REG_DCVS_INTR_CLR,LMH_DCVS_INTR_ALL);
	if(parent->chip&&parent->chip->enable)parent->chip->enable(parent);
}

static void qcom_lmh_irq_disable(irq_data*data){
	irq_data*parent=data?data->parent_data:NULL;
	if(parent&&parent->chip&&parent->chip->disable)
		parent->chip->disable(parent);
}

static void qcom_lmh_irq_eoi(irq_data*data,uint64_t token){
	irq_data*parent=data?data->parent_data:NULL;
	if(parent&&parent->chip&&parent->chip->eoi)
		parent->chip->eoi(parent,token);
}

static int qcom_lmh_irq_set_type(irq_data*data,irq_type type){
	irq_data*parent=data?data->parent_data:NULL;
	if(unlikely(!parent||!parent->chip||!parent->chip->set_type))return ENOTSUP;
	return parent->chip->set_type(parent,type);
}

static int qcom_lmh_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	qcom_lmh*lmh=domain?domain->host_data:NULL;
	if(unlikely(!lmh||!spec||!hwirq||!type||spec->param_count!=1||spec->param[0]!=0))return EINVAL;
	*hwirq=0;
	*type=lmh->parent_type;
	return 0;
}

static int qcom_lmh_irq_map(irq_domain*domain,irq_data*data){
	qcom_lmh*lmh=domain?domain->host_data:NULL;
	if(unlikely(!lmh||!data||data->hwirq!=0||!lmh->parent_data||!lmh->parent_data->chip))return EINVAL;
	if(lmh->parent_data->flags&IRQ_DATA_HAS_CHILD)return EBUSY;
	data->chip=&lmh->chip;
	data->chip_data=lmh;
	data->parent_data=lmh->parent_data;
	return 0;
}

static const irq_domain_ops qcom_lmh_irq_domain_ops={
	.translate=qcom_lmh_irq_translate,
	.map=qcom_lmh_irq_map,
};

static int qcom_lmh_cpu_node_id(device*dev,uint32_t*node_id){
	of_phandle_args target;
	fdt tree;
	int r;
	if(unlikely(!dev||!node_id))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(&dev->of,"cpus",0,0,&target))!=0)return r;
	if(!(tree=of_node_get_fdt(&target.node)))return EINVAL;
	for(size_t index=0;index<ARRAY_SIZE(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(!processor||of_node_get_fdt(&processor->of)!=tree||processor->of.node!=target.node.node)continue;
		if(processor->index==0)*node_id=LMH_CLUSTER0_NODE_ID;
		else if(processor->index==4)*node_id=LMH_CLUSTER1_NODE_ID;
		else return EINVAL;
		return 0;
	}
	return EPROBE_DEFER;
}

static int qcom_lmh_set_algorithm(qcom_lmh*lmh,unsigned index,bool enable){
	int r;
	if(unlikely(!lmh||index>=ARRAY_SIZE(qcom_lmh_algorithms)))return EINVAL;
	r=qcom_scm_lmh_dcvsh(qcom_lmh_algorithms[index],LMH_ALGO_MODE_ENABLE,enable,LMH_NODE_DCVS,lmh->node_id,0);
	if(!r){
		if(enable)lmh->enabled_algorithms|=(unsigned)BIT(index);
		else lmh->enabled_algorithms&=~(unsigned)BIT(index);
	}
	return r;
}

static int qcom_lmh_apply_firmware_state(qcom_lmh*lmh,unsigned algorithm_mask,bool profile_enabled){
	int first=0,r;
	if(unlikely(!lmh||algorithm_mask&~((1U<<ARRAY_SIZE(qcom_lmh_algorithms))-1U)))
		return EINVAL;
	if(lmh->profile_enabled&&!profile_enabled){
		r=qcom_scm_lmh_profile_change(0);
		if(!r)lmh->profile_enabled=false;
		else first=r;
	}
	for(unsigned index=ARRAY_SIZE(qcom_lmh_algorithms);index--;)
		if((lmh->enabled_algorithms&BIT(index))&&!(algorithm_mask&BIT(index))){
			r=qcom_lmh_set_algorithm(lmh,index,false);
			if(r&&!first)first=r;
		}
	for(unsigned index=0;index<ARRAY_SIZE(qcom_lmh_algorithms);index++)
		if(!(lmh->enabled_algorithms&BIT(index))&&(algorithm_mask&BIT(index))){
			r=qcom_lmh_set_algorithm(lmh,index,true);
			if(r&&!first)first=r;
		}
	if(!lmh->profile_enabled&&profile_enabled){
		r=qcom_scm_lmh_profile_change(LMH_PROFILE_ENABLED);
		if(!r)lmh->profile_enabled=true;
		else if(!first)first=r;
	}
	return first;
}

static int qcom_lmh_enable_algorithms(qcom_lmh*lmh){
	int r;
	for(unsigned index=0;index<ARRAY_SIZE(qcom_lmh_algorithms);index++){
		r=qcom_lmh_set_algorithm(lmh,index,true);
		if(!r)continue;
		if(index==ARRAY_SIZE(qcom_lmh_algorithms)-1U)return r;
		dev_warn(lmh->dev,"failed to enable LMH algorithm %#x: %s",qcom_lmh_algorithms[index],strerror(r));
	}
	if((r=qcom_scm_lmh_profile_change(LMH_PROFILE_ENABLED))!=0)return r;
	lmh->profile_enabled=true;
	return 0;
}

static int qcom_lmh_program_thresholds(qcom_lmh*lmh,uint32_t arm,uint32_t high,uint32_t low){
	int r;
	if((r=qcom_scm_lmh_dcvsh(LMH_SUB_FN_THERMAL,LMH_TH_ARM_THRESHOLD,arm,LMH_NODE_DCVS,lmh->node_id,0))!=0)return r;
	if((r=qcom_scm_lmh_dcvsh(LMH_SUB_FN_THERMAL,LMH_TH_HI_THRESHOLD,high,LMH_NODE_DCVS,lmh->node_id,0))!=0)return r;
	return qcom_scm_lmh_dcvsh(LMH_SUB_FN_THERMAL,LMH_TH_LOW_THRESHOLD,low,LMH_NODE_DCVS,lmh->node_id,0);
}

static int qcom_lmh_probe(device*dev){
	const qcom_lmh_match_data*match;
	qcom_lmh*lmh;
	irq_data*parent_data;
	uint32_t temp_arm,temp_high,temp_low,cells;
	int cleanup,r;
	if(
		unlikely(
			!dev||!(lmh=dev->data)||!dev->of.match||!(match=dev->of.match->data)||!dev->res||dev->res->next||
			dev->res->base>(uint64_t)(uintptr_t)-1||dev->res->length<LMH_REG_DCVS_INTR_CLR+sizeof(uint32_t)
		)
	)return ENODEV;
	memzero(lmh,sizeof(*lmh));
	lmh->dev=dev;
	lmh->base=(uint8_t*)(uintptr_t)dev->res->base;
	if(!qcom_scm_is_available())return EPROBE_DEFER;
	if(!qcom_scm_lmh_dcvsh_available())return ENOTSUP;
	if(of_read_u32(&dev->of,"#interrupt-cells",&cells)!=0||cells!=1U)
		return EINVAL;
	if((r=qcom_lmh_cpu_node_id(dev,&lmh->node_id))!=0)return r;
	if((r=of_read_u32(&dev->of,"qcom,lmh-temp-arm-millicelsius",&temp_arm))!=0)return r;
	if((r=of_read_u32(&dev->of,"qcom,lmh-temp-high-millicelsius",&temp_high))!=0)return r;
	if((r=of_read_u32(&dev->of,"qcom,lmh-temp-low-millicelsius",&temp_low))!=0)return r;
	if(match->enable_algorithms&&(r=qcom_lmh_enable_algorithms(lmh))!=0)
		goto fail_firmware;
	if((r=qcom_lmh_program_thresholds(lmh,temp_arm,temp_high,temp_low))!=0)
		goto fail_firmware;
	if((r=of_irq_get(&dev->of,0,&lmh->parent_irq,&lmh->parent_type))!=0)
		goto fail_firmware;
	if(!(parent_data=irq_get_data(lmh->parent_irq))||!parent_data->domain){
		r=EPROBE_DEFER;
		goto fail_firmware;
	}
	lmh->parent_data=parent_data;
	if(lmh->parent_type==IRQ_TYPE_NONE)lmh->parent_type=IRQ_TYPE_LEVEL_HIGH;
	lmh->chip=(irq_chip){
		.name="qcom-lmh",
		.data=lmh,
		.enable=qcom_lmh_irq_enable,
		.disable=qcom_lmh_irq_disable,
		.eoi=qcom_lmh_irq_eoi,
		.set_type=qcom_lmh_irq_set_type,
	};
	lmh->domain=irq_domain_create(
		"qcom-lmh",
		of_node_get_fdt(&dev->of),
		dev->of.node,
		LMH_IRQ_COUNT,
		&lmh->chip,
		&qcom_lmh_irq_domain_ops,
		lmh,
		parent_data->domain,
		0
	);
	if(!lmh->domain){
		r=errno?:ENOMEM;
		goto fail_firmware;
	}
	dev_info(dev,"Qualcomm LMH node %#x on parent IRQ %u",lmh->node_id,lmh->parent_irq);
	return 0;

fail_firmware:
	cleanup=qcom_lmh_apply_firmware_state(lmh,0,false);
	if(cleanup)dev_error(dev,"failed to roll back LMH firmware state: %s",strerror(cleanup));
	return r;
}

static int qcom_lmh_remove(device*dev){
	qcom_lmh*lmh=dev?dev->data:NULL;
	unsigned algorithms;
	bool profile;
	int restore,r;
	if(unlikely(!lmh))return EINVAL;
	if(lmh->domain&&(r=irq_domain_dispose_mappings(lmh->domain))!=0)
		return r;
	algorithms=lmh->enabled_algorithms;
	profile=lmh->profile_enabled;
	if((r=qcom_lmh_apply_firmware_state(lmh,0,false))!=0){
		restore=qcom_lmh_apply_firmware_state(lmh,algorithms,profile);
		if(restore)dev_error(dev,"failed to restore LMH after remove error: %s",strerror(restore));
		return r;
	}
	if(lmh->domain&&(r=irq_domain_remove(lmh->domain))!=0){
		restore=qcom_lmh_apply_firmware_state(lmh,algorithms,profile);
		if(restore)dev_error(dev,"failed to restore LMH after domain error: %s",strerror(restore));
		return r;
	}
	lmh->domain=NULL;
	lmh->parent_data=NULL;
	return 0;
}

static const qcom_lmh_match_data qcom_lmh_default={0};
static const qcom_lmh_match_data qcom_lmh_sdm845={.enable_algorithms=true};

static const of_match qcom_lmh_matches[]={
	{"qcom,sc8180x-lmh",&qcom_lmh_default},
	{"qcom,sdm845-lmh",&qcom_lmh_sdm845},
	{"qcom,sm8150-lmh",&qcom_lmh_default},
	{NULL,NULL},
};

static driver qcom_lmh_driver={
	.id="qcom-lmh",
	.name="Qualcomm Limits Management Hardware",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_lmh),
	.probe=qcom_lmh_probe,
	.remove=qcom_lmh_remove,
	.of=(of_match*)qcom_lmh_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_lmh_driver);

static int qcom_lmh_virtual_temp(thermal_device*thermal,unsigned channel,int*value){
	(void)thermal;
	if(channel||!value)return EINVAL;
	/* Downstream LMH is a virtual trip controller without a temperature ADC. */
	*value=75000;
	return 0;
}

static int qcom_lmh_high_trip(thermal_device*thermal,unsigned channel,int value){
	qcom_lmh*lmh=thermal->private;
	if(channel||value>=120000||value<=500||value<=(int)lmh->arm_threshold)return EINVAL;
	return qcom_lmh_program_thresholds(lmh,lmh->arm_threshold,value,value-500);
}

static const thermal_ops qcom_lmh_thermal_ops={
	.get_temp=qcom_lmh_virtual_temp,.set_high_trip=qcom_lmh_high_trip,
};

static int qcom_lmh_downstream_remove(device*dev){
	qcom_lmh*lmh=dev->data;
	int r;
	if(lmh->thermal.registered&&(r=thermal_device_unregister(&lmh->thermal))!=0)return r;
	for(unsigned i=ARRAY_SIZE(qcom_lmh_algorithms);i--;)
		if((lmh->enabled_algorithms&BIT(i))&&(r=qcom_lmh_set_algorithm(lmh,i,false))!=0)return r;
	if(lmh->sense_enabled){
		if((r=regulator_disable(lmh->sense))!=0)return r;
		lmh->sense_enabled=false;
	}
	if(lmh->sense){regulator_put(lmh->sense);lmh->sense=NULL;}
	for(unsigned i=ARRAY_SIZE(lmh->refs);i--;){
		if(lmh->refs_enabled[i]){
			if((r=regulator_disable(lmh->refs[i]))!=0)return r;
			lmh->refs_enabled[i]=false;
		}
		if(lmh->refs[i]){regulator_put(lmh->refs[i]);lmh->refs[i]=NULL;}
	}
	return 0;
}

static int qcom_lmh_reference(qcom_lmh*lmh,unsigned index,const char*name,const char*settings){
	uint32_t min,max,load;
	int r;
	char property[64];
	snprintf(property,sizeof(property),"%s-supply",name);
	if(!fdt_getprop(device_get_fdt(lmh->dev),lmh->dev->of.node,property,NULL))return 0;
	if(of_read_u32_index(&lmh->dev->of,settings,0,&min)||
	   of_read_u32_index(&lmh->dev->of,settings,1,&max)||
	   of_read_u32_index(&lmh->dev->of,settings,2,&load)||
	   min>max||max>INT_MAX||load>INT_MAX)return EINVAL;
	if(!(lmh->refs[index]=regulator_get(lmh->dev,name)))return errno?:EPROBE_DEFER;
	if((r=regulator_set_voltage(lmh->refs[index],min,max))!=0)return r;
	if((r=regulator_set_load(lmh->refs[index],load))!=0)return r;
	if((r=regulator_enable(lmh->refs[index]))!=0)return r;
	lmh->refs_enabled[index]=true;
	return 0;
}

static bool qcom_lmh_has_cpus(device*dev){
	fdt tree=device_get_fdt(dev);
	int parent=fdt_path_offset(tree,"/cpus"),node;
	if(parent<0)return false;
	fdt_for_each_subnode(node,tree,parent){
		of_node cpu={.fdt=dev->of.fdt,.node=node};
		of_phandle_args args;
		if(of_is_enabled(&cpu)&&
		   !of_parse_phandle_with_fixed_args(&cpu,"qcom,lmh-dcvs",0,0,&args)&&
		   args.node.node==dev->of.node)return true;
	}
	return false;
}

static int qcom_lmh_downstream_probe(device*dev){
	qcom_lmh *lmh;
	fdt tree;
	uint32_t affinity,high=0,arm=0;
	int depth=0,r;
	if (unlikely(!dev || !dev->data))
		return EINVAL;
	lmh = dev->data;
	tree = device_get_fdt(dev);
	memzero(lmh, sizeof(*lmh));
	lmh->dev=dev;
	if(!qcom_lmh_has_cpus(dev)){
		r=qcom_lmh_reference(lmh,0,"isens_vref_1p8","isens-vref-1p8-settings");
		if(!r)r=qcom_lmh_reference(lmh,1,"isens_vref_0p8","isens-vref-0p8-settings");
		if(r)goto fail;
		return 0;
	}
	if(of_read_u32(&dev->of,"qcom,affinity",&affinity)||affinity>1)return EINVAL;
	lmh->node_id=affinity?LMH_CLUSTER1_NODE_ID:LMH_CLUSTER0_NODE_ID;
	if(!qcom_scm_is_available())return EPROBE_DEFER;
	if(!qcom_scm_lmh_dcvsh_available())return ENOTSUP;
	for(int at=fdt_next_node(tree,-1,&depth);at>=0;at=fdt_next_node(tree,at,&depth)){
		of_node zone={.fdt=dev->of.fdt,.node=at};
		of_phandle_args sensor;
		if(!of_is_enabled(&zone)||of_parse_phandle_with_fixed_args(&zone,"thermal-sensors",0,0,&sensor))continue;
		if(sensor.node.node!=dev->of.node)continue;
		int trips=fdt_subnode_offset(tree,at,"trips"),trip;
		if(trips<0)continue;
		fdt_for_each_subnode(trip,tree,trips){
			uint32_t temperature,hysteresis;
			if(fdt_getprop_u32(tree,trip,"temperature",0,&temperature)||
				fdt_getprop_u32(tree,trip,"hysteresis",0,&hysteresis)||hysteresis>=temperature)continue;
			if(!high||temperature<high){high=temperature;arm=temperature-hysteresis;}
		}
	}
	if(!high||high>=120000||high<=500)return EINVAL;
	lmh->arm_threshold=arm;
	if(fdt_getprop(tree,dev->of.node,"isens_vref-supply",NULL)){
		uint32_t min,max,load;
		if(of_read_u32_index(&dev->of,"isens-vref-settings",0,&min)||
			of_read_u32_index(&dev->of,"isens-vref-settings",1,&max)||
			of_read_u32_index(&dev->of,"isens-vref-settings",2,&load)||max>INT_MAX||load>INT_MAX||min>max)return EINVAL;
		if(!(lmh->sense=regulator_get(dev,"isens_vref")))return errno?:EPROBE_DEFER;
		if((r=regulator_set_voltage(lmh->sense,min,max))!=0)goto fail;
		if((r=regulator_set_load(lmh->sense,load))!=0)goto fail;
		if((r=regulator_enable(lmh->sense))!=0)goto fail;
		lmh->sense_enabled=true;
	}
	if((r=qcom_lmh_enable_algorithms(lmh))!=0)goto fail;
	if((r=qcom_lmh_program_thresholds(lmh,arm,high,high-500))!=0)goto fail;
	lmh->thermal=(thermal_device){
		.name=dev->id,.dev=dev,.ops=&qcom_lmh_thermal_ops,.private=lmh,.channels=1,
	};
	if((r=thermal_device_register(&lmh->thermal))==0)return 0;
fail:
	{
		int cleanup=qcom_lmh_downstream_remove(dev);
		if(cleanup)dev->remove_pending=true;
		return cleanup?:r;
	}
}

static of_match qcom_lmh_downstream_matches[]={{"qcom,msm-hw-limits",NULL},{NULL,NULL}};
static driver qcom_lmh_downstream_driver={
	.id="qcom-lmh-downstream",.name="Qualcomm LMH trip controller",.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_lmh),.probe=qcom_lmh_downstream_probe,.remove=qcom_lmh_downstream_remove,
	.of=qcom_lmh_downstream_matches,
};
REGISTER_DRIVER(qcom_lmh_downstream_driver);
