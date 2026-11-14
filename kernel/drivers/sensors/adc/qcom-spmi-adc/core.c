/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC5/ADC7, based on Linux qcom-spmi-adc5.c. */

#define TAG "qcom-spmi-adc"
#include"qcom-spmi-adc.h"

const qcom_adc_prescale qcom_adc_prescales[QCOM_ADC_PRESCALE_COUNT]={
	{1,1},{1,3},{1,4},{1,6},{1,20},{1,8},{10,81},{1,10},{1,16},
	{40,41},{32,100},{16,100},{1280,4100},{640,4100},
	{1000,305185},{1000,610370},{1000,366220},{1000,732440},{1000,1220740},
};

const qcom_adc_variant adc5_variant={
	.generation=QCOM_ADC5,
	.full_scale=ADC5_FULL_SCALE,
	.full_scale_cur=ADC5_CURRENT_FULL_SCALE,
	.raw_max=ADC7_RATIO_MAX,
	.decimation={250,420,840},
	.settle1={15,100,200,300,400,500,600,700,800,900,1,2,4,6,8,10},
	.settle2={15,100,200,300,400,500,600,700,1,2,4,8,16,32,64,128},
};
const qcom_adc_variant adc7_variant={
	.generation=QCOM_ADC7,
	.full_scale=ADC5_FULL_SCALE,
	.raw_max=ADC7_RATIO_MAX,
	.decimation={85,340,1360},
	.settle2={15,100,200,300,400,500,600,700,1000,2000,4000,8000,16000,32000,64000,128000},
};
const qcom_adc_variant adc5_rev2_variant={
	.generation=QCOM_ADC5_REV2,
	.full_scale=ADC5_REV2_FULL_SCALE,
	.full_scale_cur=ADC5_REV2_CURRENT_FULL_SCALE,
	.raw_max=ADC7_RATIO_MAX,
	.decimation={256,512,1024},
	.settle1={0,100,200,300,400,500,600,700,800,900,1,2,4,6,8,10},
	.settle2={15,100,200,300,400,500,600,700,1,2,4,8,16,32,64,128},
};
const qcom_adc_variant adc5_gen3_variant={
	.generation=QCOM_ADC5_GEN3,
	.full_scale=ADC5_FULL_SCALE,
	.full_scale_cur=ADC5_GEN3_CURRENT_FULL_SCALE,
	.raw_max=ADC7_RATIO_MAX,
	.decimation={85,340,1360},
	.settle2={15,100,200,300,400,500,600,700,1000,2000,4000,8000,16000,32000,64000,128000},
};
const qcom_adc_variant qpnp_vadc_hc_variant={
	.generation=QCOM_ADC5_REV2,
	.full_scale=ADC5_REV2_FULL_SCALE,
	.full_scale_cur=ADC5_REV2_CURRENT_FULL_SCALE,
	.raw_max=ADC7_RATIO_MAX,
	.decimation={256,512,1024},
	.settle1={0,100,200,300,400,500,600,700,800,900,1,2,4,6,8,10},
	.settle2={15,100,200,300,400,500,600,700,1,2,4,8,16,32,64,128},
	.downstream_enums=true,
};

int qcom_adc_read_sdam(qcom_spmi_adc*adc,unsigned sdam,unsigned offset,void*data,size_t length){
	if(unlikely(!adc||sdam>=adc->base_count||(uint32_t)adc->base[sdam]+offset+length>UINT16_MAX+1U))return ERANGE;
	return spmi_read(&adc->spmi,(uint16_t)(adc->base[sdam]+offset),data,length);
}

int qcom_adc_write_sdam(qcom_spmi_adc*adc,unsigned sdam,unsigned offset,const void*data,size_t length){
	if(unlikely(!adc||sdam>=adc->base_count||(uint32_t)adc->base[sdam]+offset+length>UINT16_MAX+1U))return ERANGE;
	return spmi_write(&adc->spmi,(uint16_t)(adc->base[sdam]+offset),data,length);
}

int qcom_adc_read(qcom_spmi_adc*adc,unsigned offset,void*data,size_t length){
	return qcom_adc_read_sdam(adc,0,offset,data,length);
}

int qcom_adc_write(qcom_spmi_adc*adc,unsigned offset,const void*data,size_t length){
	return qcom_adc_write_sdam(adc,0,offset,data,length);
}

int qcom_adc_update(qcom_spmi_adc*adc,unsigned offset,uint8_t mask,uint8_t value){
	if(unlikely(!adc||!adc->base_count||(uint32_t)adc->base[0]+offset>UINT16_MAX))return ERANGE;
	return spmi_update_bits(&adc->spmi,(uint16_t)(adc->base[0]+offset),mask,value);
}

int qcom_adc_map(const qcom_adc_map_point*points,unsigned count,int32_t input,int*output){
	unsigned i=0;
	int64_t value;
	if(unlikely(!points||!count||!output))return EINVAL;
	while(i<count&&points[i].x>input)i++;
	if(i==0)*output=points[0].y;
	else if(i==count)*output=points[count-1U].y;
	else{
		value=(int64_t)(input-points[i-1U].x)*
			(points[i].y-points[i-1U].y);
		value/=points[i].x-points[i-1U].x;
		*output=points[i-1U].y+(int)value;
	}
	return 0;
}

int32_t qcom_adc_map_inverse(const qcom_adc_map_point*points,unsigned count,int input){
	unsigned i=0;
	int64_t value;
	while(i<count&&points[i].y<input)i++;
	if(i==0)return points[0].x;
	if(i==count)return points[count-1U].x;
	value=(int64_t)(input-points[i-1U].y)*
		(points[i].x-points[i-1U].x);
	value/=points[i].y-points[i-1U].y;
	return points[i-1U].x+(int32_t)value;
}

static int qcom_adc_prescale_index(uint32_t numerator,uint32_t denominator){
	for(unsigned i=0;i<ARRAY_SIZE(qcom_adc_prescales);i++)
		if(qcom_adc_prescales[i].numerator==numerator&&qcom_adc_prescales[i].denominator==denominator)return (int)i;
	return -1;
}

static int qcom_adc_table_index(uint32_t value,const uint32_t*table,unsigned count){
	for(unsigned i=0;i<count;i++)if(table[i]==value)return (int)i;
	return -1;
}

static int qcom_adc_decimation_index(const qcom_adc_variant*variant,uint32_t value){
	for(unsigned i=0;i<ARRAY_SIZE(variant->decimation);i++)
		if(variant->decimation[i]==value)return (int)i;
	return -1;
}

static bool qcom_adc_property_present(fdt tree,int node,const char*name){
	return fdt_getprop(tree,node,name,NULL)!=NULL;
}

static int qcom_adc_downstream_scale(uint32_t value,qcom_adc_scale*scale){
	switch(value){
	case 0:*scale=QCOM_ADC_SCALE_VOLTAGE;return 0;
	case 2:case 4:*scale=QCOM_ADC_SCALE_THERM_100K;return 0;
	case 3:*scale=QCOM_ADC_SCALE_DIE_TEMP;return 0;
	default:return EINVAL;
	}
}

static int qcom_adc_downstream_calibration(fdt tree,int node,uint8_t*calibration){
	const char*value=fdt_getprop(tree,node,"qcom,calibration-type",NULL);
	if(!value)return EINVAL;
	if(strcmp(value,"absolute")==0)*calibration=2;
	else if(strcmp(value,"ratiometric")==0)*calibration=1;
	else if(strcmp(value,"no_cal")==0)*calibration=0;
	else return EINVAL;
	return 0;
}

static int qcom_adc_channel_defaults(const qcom_adc_variant*variant,uint8_t channel,bool gen4,uint8_t*prescale,qcom_adc_scale*scale){
	*prescale=0;
	*scale=QCOM_ADC_SCALE_VOLTAGE;
	/* Channels marked qcom,adc5-gen4 sit on a gen4 PMIC behind the gen3 arbiter (downstream gen4 table). */
	if(variant->generation==QCOM_ADC5_GEN3&&gen4){
		switch(channel){
		case 0x00:case 0x01:case 0x02:return 0;
		case 0x03:case 0x18:*scale=QCOM_ADC_SCALE_DIE_TEMP_ADC7;return 0;
		case 0x10:*scale=QCOM_ADC_SCALE_CHG_TEMP_PM7;return 0;
		case 0x11:case 0x12:*prescale=4;return 0;
		case 0x17:*prescale=10;*scale=QCOM_ADC_SCALE_CURRENT;return 0;
		case 0x44:case 0x45:case 0x46:case 0x47:case 0x48:case 0x49:
		case 0x4a:case 0x4b:case 0x4c:case 0x4d:case 0x5e:
			*scale=QCOM_ADC_SCALE_THERM_100K_ADC7;return 0;
		case 0x8e:case 0x8f:*prescale=1;return 0;
		case 0xa1:*prescale=15;*scale=QCOM_ADC_SCALE_CURRENT;return 0;
		default:return EINVAL;
		}
	}
	if(variant->generation==QCOM_ADC5_GEN3){
		switch(channel){
		case 0x00:case 0x01:return 0;
		case 0x06:*prescale=9;*scale=QCOM_ADC_SCALE_SMB_TEMP_PM7;return 0;
		case 0x10:*scale=QCOM_ADC_SCALE_CHG_TEMP_PM7;return 0;
		case 0x11:case 0x12:*prescale=8;return 0;
		case 0x17:*prescale=10;*scale=QCOM_ADC_SCALE_CURRENT;return 0;
		case 0x18:*scale=QCOM_ADC_SCALE_DIE_TEMP_LITE;return 0;
		case 0x19:*prescale=12;*scale=QCOM_ADC_SCALE_CURRENT;return 0;
		case 0x1b:*prescale=13;*scale=QCOM_ADC_SCALE_CURRENT;return 0;
		case 0xa1:*prescale=16;*scale=QCOM_ADC_SCALE_CURRENT_RAW;return 0;
		case 0x03:*scale=QCOM_ADC_SCALE_DIE_TEMP_ADC7;return 0;
		case 0x44:case 0x45:case 0x46:case 0x47:case 0x48:case 0x49:
		case 0x4a:case 0x4b:case 0x4c:case 0x4d:
			*scale=QCOM_ADC_SCALE_THERM_100K_ADC7;return 0;
		case 0x8e:case 0x8f:*prescale=1;return 0;
		default:return EINVAL;
		}
	}
	if(variant->generation==QCOM_ADC7){
		switch(channel){
		case 0x00:case 0x01:case 0x0a:case 0x0b:case 0x0c:case 0x0d:
			return 0;
		case 0x08:*scale=QCOM_ADC_SCALE_MILLIVOLT;return 0;
		case 0x03:*scale=QCOM_ADC_SCALE_DIE_TEMP_ADC7;return 0;
		case 0x44:case 0x45:case 0x46:case 0x47:case 0x48:case 0x49:
		case 0x4a:case 0x4b:case 0x4c:case 0x4d:
			*scale=QCOM_ADC_SCALE_THERM_100K_ADC7;return 0;
		case 0x8e:*prescale=1;return 0;
		case 0x8f:*prescale=3;return 0;
		default:return EINVAL;
		}
	}
	if(variant->generation==QCOM_ADC5_REV2){
		switch(channel){
		case 0x00:case 0x01:case 0x02:return 0;
		case 0x06:*scale=QCOM_ADC_SCALE_DIE_TEMP;return 0;
		case 0x4c:case 0x4d:case 0x4e:case 0x4f:case 0x50:case 0x51:
			*scale=QCOM_ADC_SCALE_THERM_100K;return 0;
		case 0x83:case 0x84:case 0x85:*prescale=1;return 0;
		default:return EINVAL;
		}
	}
	switch(channel){
	case 0x00:case 0x01:case 0x07:return 0;
	case 0x06:*scale=QCOM_ADC_SCALE_DIE_TEMP;return 0;
	case 0x08:*prescale=8;return 0;
	case 0x09:*scale=QCOM_ADC_SCALE_CHG_TEMP;return 0;
	case 0x0e:*scale=QCOM_ADC_SCALE_SMB_TEMP;return 0;
	case 0x1e:*prescale=3;return 0;
	case 0x4b:return 0;
	case 0x4c:case 0x4d:case 0x4e:case 0x4f:
	case 0x52:case 0x53:case 0x54:case 0x55:
		*scale=QCOM_ADC_SCALE_THERM_100K;return 0;
	case 0x83:case 0x84:case 0x85:case 0x99:*prescale=1;return 0;
	default:return EINVAL;
	}
}

qcom_adc_channel*qcom_adc_find_channel(qcom_spmi_adc*adc,unsigned virtual_channel){
	for(unsigned i=0;i<adc->channel_count;i++)
		if(adc->channel[i].virtual_channel==virtual_channel)
			return &adc->channel[i];
	return NULL;
}

static int qcom_adc_parse_channel(qcom_spmi_adc*adc,fdt tree,int node,qcom_adc_channel*channel,const uint32_t*settle_table){
	uint32_t virtual_channel,value,numerator,denominator;
	int index,length;
	if(fdt_getprop_u32(tree,node,"reg",0,&virtual_channel)<0)return EINVAL;
	if(adc->variant->generation==QCOM_ADC7||adc->variant->generation==QCOM_ADC5_GEN3){
		if(virtual_channel>=ADC7_MAX_VIRTUAL_CHANNEL)return ERANGE;
		channel->sid=(uint8_t)(virtual_channel>>8);
		channel->channel=(uint8_t)virtual_channel;
	}else{
		if(virtual_channel>=ADC5_MAX_CHANNEL)return ERANGE;
		channel->channel=(uint8_t)virtual_channel;
	}
	channel->virtual_channel=virtual_channel;
	channel->label=fdt_getprop(tree,node,"label",&length);
	if(channel->label&&(length<=0||!memchr(channel->label,0,(size_t)length)))return EINVAL;
	channel->full_scale_cur=adc->variant->full_scale_cur;
	channel->raw_max=adc->variant->raw_max;
	if(qcom_adc_channel_defaults(
		adc->variant,channel->channel,qcom_adc_property_present(tree,node,"qcom,adc5-gen4"),
		&channel->prescale,&channel->scale
	)!=0)return EINVAL;
	if(adc->variant->generation==QCOM_ADC5_GEN3&&
		qcom_adc_property_present(tree,node,"qcom,adc5-gen4")){
		channel->full_scale_cur=ADC5_GEN4_CURRENT_FULL_SCALE;
		channel->raw_max=ADC5_GEN4_RATIO_MAX;
	}
	channel->decimation=2;
	channel->average=0;
	channel->settle=0;
	channel->calibration=qcom_adc_property_present(tree,node,"qcom,ratiometric")?1:2;
	channel->calibration_value=0;
	channel->tm=qcom_adc_property_present(tree,node,"qcom,adc-tm");
	if(adc->variant->generation==QCOM_ADC5_GEN3&&
	   qcom_adc_property_present(tree,node,"qcom,adc-tm-type")){
		if(fdt_getprop_u32(tree,node,"qcom,adc-tm-type",0,&value)<0)return EINVAL;
		if(value>2U)return ENOTSUP;
		channel->tm=value!=0;
		channel->tm_iio=value==2U;
	}
	if(fdt_getprop_u32(tree,node,"qcom,decimation",0,&value)>=0){
		if(adc->variant->downstream_enums){
			if(value>=ARRAY_SIZE(adc->variant->decimation))return EINVAL;
			channel->decimation=(uint8_t)value;
		}else{
			if((index=qcom_adc_decimation_index(adc->variant,value))<0)return EINVAL;
			channel->decimation=(uint8_t)index;
		}
	}
	if(adc->variant->downstream_enums){
		if((qcom_adc_downstream_calibration(tree,node,&channel->calibration))!=0)return EINVAL;
		if(fdt_getprop_u32(tree,node,"qcom,pre-div-channel-scaling",0,&value)<0||value>=QCOM_ADC_PRESCALE_COUNT)return EINVAL;
		channel->prescale=(uint8_t)value;
		if(fdt_getprop_u32(tree,node,"qcom,scale-function",0,&value)<0||qcom_adc_downstream_scale(value,&channel->scale)!=0)return EINVAL;
		if(fdt_getprop_u32(tree,node,"qcom,hw-settle-time",0,&value)<0||value>=ARRAY_SIZE(adc->variant->settle1))return EINVAL;
		channel->settle=(uint8_t)value;
		if(fdt_getprop_u32(tree,node,"qcom,fast-avg-setup",0,&value)<0||value>ADC5_FAST_AVG_SAMPLES)return EINVAL;
		channel->average=(uint8_t)value;
		if(fdt_getprop_u32(tree,node,"qcom,cal-val",0,&value)>=0){
			if(value>1U)return EINVAL;
			channel->calibration_value=(uint8_t)value;
		}
		return 0;
	}
	if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",0,&numerator)>=0){
		if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",1,&denominator)<0)return EINVAL;
		if((index=qcom_adc_prescale_index(numerator,denominator))<0)return EINVAL;
		channel->prescale=(uint8_t)index;
	}
	if(fdt_getprop_u32(tree,node,"qcom,hw-settle-time",0,&value)>=0){
		if((index=qcom_adc_table_index(value,settle_table,16))<0)return EINVAL;
		channel->settle=(uint8_t)index;
	}
	if(fdt_getprop_u32(tree,node,"qcom,avg-samples",0,&value)>=0){
		if(!value||value>16U||(value&(value-1U)))return EINVAL;
		channel->average=(uint8_t)__builtin_ctz(value);
	}
	return 0;
}

int qcom_adc_parse_channels(qcom_spmi_adc*adc){
	fdt tree=device_get_fdt(adc->dev);
	uint8_t revision[2]={0};
	const uint32_t*settle_table;
	unsigned count=0,index=0;
	int node,r;
	if(!tree)return ENODEV;
	fdt_for_each_subnode(node,tree,adc->dev->of.node)
		if(fdt_is_enabled(tree,node))count++;
	if(!count||count>ADC5_MAX_CONFIGURED_CHANNELS)return EINVAL;
	if(adc->variant->generation==QCOM_ADC7||adc->variant->generation==QCOM_ADC5_GEN3)
		settle_table=adc->variant->settle2;
	else{
		settle_table=adc->variant->settle1;
		if(qcom_adc_read(adc,ADC5_USR_REVISION1,revision,sizeof(revision))==0&&(revision[1]>5U||(revision[1]==5U&&revision[0]>=3U)))
			settle_table=adc->variant->settle2;
	}
	if(!(adc->channel=zalloc(sizeof(*adc->channel)*count)))return ENOMEM;
	fdt_for_each_subnode(node,tree,adc->dev->of.node){
		if(!fdt_is_enabled(tree,node))continue;
		if((r=qcom_adc_parse_channel(adc,tree,node,&adc->channel[index],settle_table))!=0)return r;
		for(unsigned i=0;i<index;i++)
			if(adc->channel[i].virtual_channel==adc->channel[index].virtual_channel)return EEXIST;
		index++;
	}
	adc->channel_count=count;
	return 0;
}

int qcom_adc_gen3_wait_handshake(qcom_spmi_adc*adc){
	uint8_t status,request;
	int r;
	for(unsigned retry=0;retry<ADC5_GEN3_HS_RETRIES;retry++){
		if((r=qcom_adc_read(adc,ADC5_GEN3_HS,&status,1))!=0)return r;
		if(status==ADC5_GEN3_HS_READY){
			if((r=qcom_adc_read(adc,ADC5_GEN3_CONV_REQ,&request,1))!=0)
				return r;
			if(!request)return 0;
		}
		task_msleep(ADC5_GEN3_HS_DELAY_MS);
	}
	return ETIMEDOUT;
}

int qcom_adc_gen3_status_clear(qcom_spmi_adc*adc,unsigned offset,uint8_t value){
	uint8_t channel=0,request=ADC5_GEN3_CONV_REQ_REQUEST;
	int r;
	if((r=qcom_adc_write(adc,offset,&value,1))!=0)return r;
	if((r=qcom_adc_write(adc,ADC5_GEN3_PERPH_CH,&channel,1))!=0)return r;
	return qcom_adc_write(adc,ADC5_GEN3_CONV_REQ,&request,1);
}

int qcom_adc_gen3_configure(qcom_spmi_adc*adc,qcom_adc_channel*channel){
	uint8_t buffer[ADC5_GEN3_CONFIG_REGS],request=ADC5_GEN3_CONV_REQ_REQUEST;
	int r;
	if((r=qcom_adc_read(adc,ADC5_GEN3_SID,buffer,sizeof(buffer)))!=0)
		return r;
	buffer[0]=channel->sid&ADC5_GEN3_SID_MASK;
	buffer[1]=ADC5_GEN3_CHAN_CONV_REQ;
	buffer[2]=ADC5_GEN3_TIME_IMMEDIATE;
	buffer[3]=(uint8_t)((buffer[3]&
		~(ADC5_GEN3_DIG_PARAM_CAL_MASK|ADC5_GEN3_DIG_PARAM_DEC_MASK))|
		(channel->calibration<<4)|(channel->decimation<<2));
	buffer[4]=(uint8_t)(ADC5_GEN3_FAST_AVG_ENABLE|
		(channel->average&ADC5_GEN3_FAST_AVG_MASK));
	buffer[5]=channel->channel;
	buffer[6]=(uint8_t)((buffer[6]&~ADC5_GEN3_SETTLE_MASK)|
		(channel->settle&ADC5_GEN3_SETTLE_MASK));
	__atomic_add_fetch(&adc->conversion_generation,1,__ATOMIC_ACQ_REL);
	completion_reinit(&adc->complete);
	if((r=qcom_adc_write(adc,ADC5_GEN3_SID,buffer,sizeof(buffer)))!=0)
		return r;
	return qcom_adc_write(adc,ADC5_GEN3_CONV_REQ,&request,1);
}
