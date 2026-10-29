/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-tsens-v2"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"tsens.h"

static device_mem*tsens_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static device_mem*tsens_named_resource(
	device*dev,const char*name,const char*alias,unsigned fallback,bool*legacy
){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int index,length;
	if(legacy)*legacy=false;
	if(unlikely(!tree||!name))return NULL;
	if(!fdt_getprop(tree,dev->of.node,"reg-names",&length))
		return length==-FDT_ERR_NOTFOUND?tsens_nth_resource(dev,fallback):NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index<0&&alias){
		index=fdt_stringlist_search(tree,dev->of.node,"reg-names",alias);
		if(index>=0&&legacy)*legacy=true;
	}
	return index>=0?tsens_nth_resource(dev,(unsigned)index):NULL;
}

static int tsens_downstream_sensor_mask(qcom_tsens*tsens,uint32_t*mask){
	const qcom_tsens_layout*layout;
	uint32_t enabled;
	if(unlikely(!tsens||!mask||!(layout=tsens->variant->layout)||
		   tsens->srot_size<layout->srot_ctrl+sizeof(uint32_t)))return EINVAL;
	enabled=(mmio_read32(tsens->srot+layout->srot_ctrl)>>layout->sensor_enable_shift)&
		layout->sensor_enable_mask;
	if(!enabled)return ENODEV;
	*mask=enabled;
	return 0;
}

static int tsens_probe(device*dev){
	qcom_tsens*tsens;
	const qcom_tsens_variant*variant;
	uint32_t sensors=0,hw_mask;
	unsigned index=0;
	bool legacy_srot=false;
	int r;
	if(unlikely(!dev||!(tsens=dev->data)||!dev->of.match||!(variant=dev->of.match->data)||!dev->res))
		return EINVAL;
	memzero(tsens,sizeof(*tsens));
	tsens->variant=variant;
	tsens->dev=dev;
	tsens->tm_res=tsens_named_resource(dev,"tm","tsens_tm_physical",0,NULL);
	tsens->srot_res=tsens_named_resource(dev,"srot","tsens_srot_physical",1,&legacy_srot);
	if(unlikely(!tsens->tm_res||!tsens->srot_res))return ENODEV;
	tsens->tm=(uint8_t*)(uintptr_t)tsens->tm_res->base;
	tsens->srot=(uint8_t*)(uintptr_t)tsens->srot_res->base;
	tsens->tm_size=tsens->tm_res->length;
	tsens->srot_size=tsens->srot_res->length;
	if(legacy_srot&&tsens->srot_size==sizeof(uint32_t))
		tsens->srot_size=tsens->variant->layout->srot_ctrl+sizeof(uint32_t);
	hw_mask=tsens->variant->hw_mask;
	r=of_read_u32(&dev->of,"#qcom,sensors",&sensors);
	if(r==0){
		if(!sensors||sensors>TSENS_MAX_SENSORS)return ERANGE;
	}else if(r==-FDT_ERR_NOTFOUND&&legacy_srot){
		if((r=tsens_downstream_sensor_mask(tsens,&hw_mask))!=0)return r;
		sensors=(uint32_t)__builtin_popcount(hw_mask);
	}else return r==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(tsens->variant->sensors&&sensors!=tsens->variant->sensors)return EINVAL;
	if(!hw_mask){
		if(tsens->variant->sensor_base+sensors>TSENS_MAX_SENSORS)return ERANGE;
		hw_mask=((uint32_t)BIT(sensors)-1U)<<tsens->variant->sensor_base;
	}
	if(hw_mask>>TSENS_MAX_SENSORS)return ERANGE;
	if((uint32_t)__builtin_popcount(hw_mask)!=sensors)return EINVAL;
	tsens->sensor_mask=hw_mask;
	tsens->sensor_first=(uint8_t)__builtin_ctz(hw_mask);
	tsens->sensor_last=(uint8_t)(31U-(uint32_t)__builtin_clz(hw_mask));
	tsens->sensor_count=(uint8_t)sensors;
	for(unsigned i=0;i<TSENS_MAX_SENSORS;i++)tsens->slope[i]=TSENS_SLOPE_DEFAULT;
	memset(tsens->sensor_ids,UINT8_MAX,sizeof(tsens->sensor_ids));
	for(unsigned id=tsens->sensor_first;id<=tsens->sensor_last;id++)
		if(hw_mask&BIT(id))tsens->sensor_ids[index++]=(uint8_t)id;
	if(index!=tsens->sensor_count)return EINVAL;
	spinlock_init(&tsens->lock);
	if((r=tsens_prepare_hardware(tsens))!=0)goto fail;
	if(tsens->variant->combined){
		r=tsens_register_one_irq(tsens,0,"combined",NULL,tsens_combined_irq);
	}else{
		r=tsens_register_one_irq(tsens,0,"uplow","tsens-upper-lower",tsens_uplow_irq);
		if(!r&&tsens->variant->ops->critical_irq)
			r=tsens_register_one_irq(tsens,1,"critical","tsens-critical",tsens_critical_irq);
	}
	if(r)goto fail;
	tsens->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&tsens_thermal_ops,
		.private=tsens,
		.channel_base=tsens->sensor_first,
		.channels=tsens->sensor_last-tsens->sensor_first+1U,
	};
	if((r=thermal_device_register(&tsens->thermal))!=0)goto fail;
	dev_info(
		dev,"Qualcomm TSENS v%u.%u (%u sensors%s%s)",
		tsens->version_major,tsens->version_minor,tsens->sensor_count,tsens->variant->combined?", combined IRQ":"",
		tsens->variant->no_rpm?", locally initialized":""
	);
	return 0;
fail:
	tsens_cleanup(tsens);
	return r;
}

static int tsens_remove(device*dev){
	qcom_tsens*tsens=dev?dev->data:NULL;
	if(unlikely(!tsens))return EINVAL;
	return tsens_cleanup(tsens);
}

#endif
#define TSENS_V2_SOC(soc) OF_MATCH("qcom," soc "-tsens",&tsens_v2_generic)

static of_match tsens_matches[]={
	TSENS_V2_SOC("eliza"),TSENS_V2_SOC("glymur"),
	TSENS_V2_SOC("kaanapali"),TSENS_V2_SOC("milos"),
	TSENS_V2_SOC("msm8953"),TSENS_V2_SOC("msm8996"),
	TSENS_V2_SOC("msm8998"),TSENS_V2_SOC("qcm2290"),
	TSENS_V2_SOC("qcs615"),TSENS_V2_SOC("qcs8300"),
	TSENS_V2_SOC("sa8255p"),TSENS_V2_SOC("sa8775p"),
	TSENS_V2_SOC("sar2130p"),TSENS_V2_SOC("sc7180"),
	TSENS_V2_SOC("sc7280"),TSENS_V2_SOC("sc8180x"),
	TSENS_V2_SOC("sc8280xp"),TSENS_V2_SOC("sdm630"),
	TSENS_V2_SOC("sdm670"),TSENS_V2_SOC("sdm845"),
	TSENS_V2_SOC("sm6115"),TSENS_V2_SOC("sm6350"),
	TSENS_V2_SOC("sm6375"),TSENS_V2_SOC("sm8150"),
	TSENS_V2_SOC("sm8250"),TSENS_V2_SOC("sm8350"),
	TSENS_V2_SOC("sm8450"),TSENS_V2_SOC("sm8550"),
	TSENS_V2_SOC("sm8650"),TSENS_V2_SOC("sm8750"),
	TSENS_V2_SOC("x1e80100"),
	OF_MATCH("qcom,tsens-v2",&tsens_v2_generic),
	OF_MATCH("qcom,msm8916-tsens",&tsens_v0_1_msm8916),
	OF_MATCH("qcom,ipq5332-tsens",&tsens_v2_ipq5332),
	OF_MATCH("qcom,ipq5424-tsens",&tsens_v2_ipq5424),
	OF_MATCH("qcom,ipq8074-tsens",&tsens_v2_ipq8074),
	OF_MATCH("qcom,ipq6018-tsens",&tsens_v2_ipq8074),
	OF_MATCH("qcom,ipq9574-tsens",&tsens_v2_ipq8074),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_tsens_acpi,tsens_matches,false);
#else
extern const struct driver_acpi_ops qcom_tsens_acpi;

static driver tsens_driver={
	.acpi=&qcom_tsens_acpi,
	.id="qcom-tsens-v2",
	.name="Qualcomm TSENS v2",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_tsens),
	.probe=tsens_probe,
	.remove=tsens_remove,
	.of=tsens_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(tsens_driver);
#endif
