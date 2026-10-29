// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SPMI PMIC legacy VADC, based on Linux qcom-spmi-vadc.c. */

#include"qcom-spmi-vadc.h"

const qcom_vadc_prescale qcom_vadc_prescales[VADC_PRESCALE_COUNT]={
	{1,1},{1,3},{1,4},{1,6},{1,20},{1,8},{10,81},{1,10},
};

#define VADC_VOLT(_name,_pre) [VADC_##_name]={\
	.name=#_name,.prescale=_pre,.type=ADC_CHANNEL_VOLTAGE,\
	.scale=VADC_SCALE_DEFAULT,\
}
#define VADC_TEMP(_name,_pre,_scale) [VADC_##_name]={\
	.name=#_name,.prescale=_pre,.type=ADC_CHANNEL_TEMPERATURE,\
	.scale=_scale,\
}
#define VADC_RAW(_name,_pre) [VADC_##_name]={\
	.name=#_name,.prescale=_pre,.type=ADC_CHANNEL_VOLTAGE,\
	.scale=VADC_SCALE_NONE,\
}

const qcom_vadc_channel_info qcom_vadc_channels[VADC_CHAN_MAX+1U]={
	VADC_VOLT(USBIN,4),
	VADC_VOLT(DCIN,4),
	VADC_RAW(VCHG_SNS,3),
	VADC_RAW(SPARE1_03,1),
	VADC_RAW(USB_ID_MV,1),
	VADC_VOLT(VCOIN,1),
	VADC_RAW(VBAT_SNS,1),
	VADC_VOLT(VSYS,1),
	VADC_TEMP(DIE_TEMP,0,VADC_SCALE_PMIC_THERM),
	VADC_VOLT(REF_625MV,0),
	VADC_VOLT(REF_1250MV,0),
	VADC_RAW(CHG_TEMP,0),
	VADC_RAW(SPARE1,0),
	VADC_TEMP(SPARE2,0,VADC_SCALE_PMI_CHG_TEMP),
	VADC_VOLT(GND_REF,0),
	VADC_VOLT(VDD_VADC,0),

	VADC_RAW(P_MUX1_1_1,0),
	VADC_RAW(P_MUX2_1_1,0),
	VADC_RAW(P_MUX3_1_1,0),
	VADC_RAW(P_MUX4_1_1,0),
	VADC_RAW(P_MUX5_1_1,0),
	VADC_RAW(P_MUX6_1_1,0),
	VADC_RAW(P_MUX7_1_1,0),
	VADC_RAW(P_MUX8_1_1,0),
	VADC_RAW(P_MUX9_1_1,0),
	VADC_RAW(P_MUX10_1_1,0),
	VADC_RAW(P_MUX11_1_1,0),
	VADC_RAW(P_MUX12_1_1,0),
	VADC_RAW(P_MUX13_1_1,0),
	VADC_RAW(P_MUX14_1_1,0),
	VADC_RAW(P_MUX15_1_1,0),
	VADC_RAW(P_MUX16_1_1,0),

	VADC_RAW(P_MUX1_1_3,1),
	VADC_RAW(P_MUX2_1_3,1),
	VADC_RAW(P_MUX3_1_3,1),
	VADC_RAW(P_MUX4_1_3,1),
	VADC_RAW(P_MUX5_1_3,1),
	VADC_RAW(P_MUX6_1_3,1),
	VADC_RAW(P_MUX7_1_3,1),
	VADC_RAW(P_MUX8_1_3,1),
	VADC_RAW(P_MUX9_1_3,1),
	VADC_RAW(P_MUX10_1_3,1),
	VADC_RAW(P_MUX11_1_3,1),
	VADC_RAW(P_MUX12_1_3,1),
	VADC_RAW(P_MUX13_1_3,1),
	VADC_RAW(P_MUX14_1_3,1),
	VADC_RAW(P_MUX15_1_3,1),
	VADC_RAW(P_MUX16_1_3,1),

	VADC_RAW(LR_MUX1_BAT_THERM,0),
	VADC_VOLT(LR_MUX2_BAT_ID,0),
	VADC_RAW(LR_MUX3_XO_THERM,0),
	VADC_RAW(LR_MUX4_AMUX_THM1,0),
	VADC_RAW(LR_MUX5_AMUX_THM2,0),
	VADC_RAW(LR_MUX6_AMUX_THM3,0),
	VADC_RAW(LR_MUX7_HW_ID,0),
	VADC_RAW(LR_MUX8_AMUX_THM4,0),
	VADC_RAW(LR_MUX9_AMUX_THM5,0),
	VADC_RAW(LR_MUX10_USB_ID,0),
	VADC_RAW(AMUX_PU1,0),
	VADC_RAW(AMUX_PU2,0),
	VADC_RAW(LR_MUX3_BUF_XO_THERM,0),

	VADC_RAW(LR_MUX1_PU1_BAT_THERM,0),
	VADC_RAW(LR_MUX2_PU1_BAT_ID,0),
	VADC_RAW(LR_MUX3_PU1_XO_THERM,0),
	VADC_TEMP(LR_MUX4_PU1_AMUX_THM1,0,VADC_SCALE_THERM_100K),
	VADC_TEMP(LR_MUX5_PU1_AMUX_THM2,0,VADC_SCALE_THERM_100K),
	VADC_TEMP(LR_MUX6_PU1_AMUX_THM3,0,VADC_SCALE_THERM_100K),
	VADC_RAW(LR_MUX7_PU1_AMUX_HW_ID,0),
	VADC_TEMP(LR_MUX8_PU1_AMUX_THM4,0,VADC_SCALE_THERM_100K),
	VADC_TEMP(LR_MUX9_PU1_AMUX_THM5,0,VADC_SCALE_THERM_100K),
	VADC_RAW(LR_MUX10_PU1_AMUX_USB_ID,0),
	VADC_TEMP(LR_MUX3_BUF_PU1_XO_THERM,0,VADC_SCALE_XOTHERM),

	VADC_RAW(LR_MUX1_PU2_BAT_THERM,0),
	VADC_RAW(LR_MUX2_PU2_BAT_ID,0),
	VADC_RAW(LR_MUX3_PU2_XO_THERM,0),
	VADC_RAW(LR_MUX4_PU2_AMUX_THM1,0),
	VADC_RAW(LR_MUX5_PU2_AMUX_THM2,0),
	VADC_RAW(LR_MUX6_PU2_AMUX_THM3,0),
	VADC_RAW(LR_MUX7_PU2_AMUX_HW_ID,0),
	VADC_RAW(LR_MUX8_PU2_AMUX_THM4,0),
	VADC_RAW(LR_MUX9_PU2_AMUX_THM5,0),
	VADC_RAW(LR_MUX10_PU2_AMUX_USB_ID,0),
	VADC_RAW(LR_MUX3_BUF_PU2_XO_THERM,0),

	VADC_RAW(LR_MUX1_PU1_PU2_BAT_THERM,0),
	VADC_RAW(LR_MUX2_PU1_PU2_BAT_ID,0),
	VADC_RAW(LR_MUX3_PU1_PU2_XO_THERM,0),
	VADC_RAW(LR_MUX4_PU1_PU2_AMUX_THM1,0),
	VADC_RAW(LR_MUX5_PU1_PU2_AMUX_THM2,0),
	VADC_RAW(LR_MUX6_PU1_PU2_AMUX_THM3,0),
	VADC_RAW(LR_MUX7_PU1_PU2_AMUX_HW_ID,0),
	VADC_RAW(LR_MUX8_PU1_PU2_AMUX_THM4,0),
	VADC_RAW(LR_MUX9_PU1_PU2_AMUX_THM5,0),
	VADC_RAW(LR_MUX10_PU1_PU2_AMUX_USB_ID,0),
	VADC_RAW(LR_MUX3_BUF_PU1_PU2_XO_THERM,0),
};

#undef VADC_VOLT
#undef VADC_TEMP
#undef VADC_RAW

static const qcom_vadc_map_point vadc_100k_map[]={
	{1758,-40000},{1742,-35000},{1719,-30000},{1691,-25000},
	{1654,-20000},{1608,-15000},{1551,-10000},{1483,-5000},
	{1404,0},{1315,5000},{1218,10000},{1114,15000},
	{1007,20000},{900,25000},{795,30000},{696,35000},
	{605,40000},{522,45000},{448,50000},{383,55000},
	{327,60000},{278,65000},{237,70000},{202,75000},
	{172,80000},{146,85000},{125,90000},{107,95000},
	{92,100000},{79,105000},{68,110000},{59,115000},
	{51,120000},{44,125000},
};

static int qcom_vadc_int(int64_t value){
	if(value>INT_MAX)return INT_MAX;
	if(value<INT_MIN)return INT_MIN;
	return (int)value;
}

static int qcom_vadc_map(const qcom_vadc_map_point*points,unsigned count,int32_t input,int*output){
	unsigned i=0;
	int64_t value;
	int32_t x0,y0,x1,y1;
	if(unlikely(!points||!count||!output))return EINVAL;
	while(i<count&&points[i].x>input)i++;
	if(i==0)*output=points[0].y;
	else if(i==count)*output=points[count-1U].y;
	else{
		x0=points[i-1U].x;y0=points[i-1U].y;
		x1=points[i].x;y1=points[i].y;
		if(y0==y1||input==x0)*output=y0;
		else if(x1==x0||input==x1)*output=y1;
		else{
			value=(int64_t)(y1-y0)*(input-x0)/(x1-x0);
			*output=qcom_vadc_int(y0+value);
		}
	}
	return 0;
}

int qcom_vadc_prescaling_from_dt(uint32_t numerator,uint32_t denominator){
	for(unsigned i=0;i<ARRAY_SIZE(qcom_vadc_prescales);i++)
		if(qcom_vadc_prescales[i].numerator==numerator&&
			qcom_vadc_prescales[i].denominator==denominator)return (int)i;
	return -1;
}

int qcom_vadc_hw_settle_from_dt(uint32_t value){
	if(value<=1000U){
		if(value%100U)return -1;
		return (int)(value/100U);
	}
	if(value>VADC_HW_SETTLE_DELAY_MAX||value%2000U)return -1;
	return (int)(value/2000U+10U);
}

int qcom_vadc_avg_samples_from_dt(uint32_t value){
	if(!value||value>VADC_AVG_SAMPLES_MAX||(value&(value-1U)))return -1;
	return (int)__builtin_ctz(value);
}

int qcom_vadc_decimation_from_dt(uint32_t value){
	if(value<VADC_DECIMATION_MIN||value>VADC_DECIMATION_MAX||(value&(value-1U)))return -1;
	return (int)__builtin_ctz(value/VADC_DECIMATION_MIN);
}

int qcom_vadc_read(qcom_spmi_vadc*adc,uint16_t offset,uint8_t*data){
	uint32_t address;
	if(unlikely(!adc||!data||(address=(uint32_t)adc->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_read(&adc->spmi,(uint16_t)address,data,1);
}

int qcom_vadc_write(qcom_spmi_vadc*adc,uint16_t offset,uint8_t data){
	uint32_t address;
	if(unlikely(!adc||(address=(uint32_t)adc->base+offset)>UINT16_MAX))return EINVAL;
	return spmi_write(&adc->spmi,(uint16_t)address,&data,1);
}

int qcom_vadc_reset(qcom_spmi_vadc*adc){
	uint8_t data;
	int r;
	if((r=qcom_vadc_write(adc,VADC_ACCESS,VADC_ACCESS_DATA))!=0)return r;
	if((r=qcom_vadc_read(adc,VADC_PERH_RESET_CTL3,&data))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_ACCESS,VADC_ACCESS_DATA))!=0)return r;
	data|=VADC_FOLLOW_WARM_RB;
	return qcom_vadc_write(adc,VADC_PERH_RESET_CTL3,data);
}

int qcom_vadc_check_revision(qcom_spmi_vadc*adc){
	uint8_t type,subtype,revision;
	int r;
	if((r=qcom_vadc_read(adc,VADC_PERPH_TYPE,&type))!=0)return r;
	if(type<VADC_PERPH_TYPE_ADC)return ENODEV;
	if((r=qcom_vadc_read(adc,VADC_PERPH_SUBTYPE,&subtype))!=0)return r;
	if(subtype<VADC_PERPH_SUBTYPE_VADC)return ENODEV;
	if((r=qcom_vadc_read(adc,VADC_REVISION2,&revision))!=0)return r;
	if(revision<VADC_REVISION2_SUPPORTED_VADC)return ENODEV;
	return 0;
}

static int qcom_vadc_configure(qcom_spmi_vadc*adc,const qcom_vadc_channel*channel){
	uint8_t mode=(uint8_t)((VADC_OP_MODE_NORMAL<<VADC_OP_MODE_SHIFT)|
		VADC_ADC_TRIM_EN|VADC_AMUX_TRIM_EN);
	int r;
	if((r=qcom_vadc_write(adc,VADC_MODE_CTL,mode))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_ADC_CH_SEL_CTL,(uint8_t)channel->channel))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_ADC_DIG_PARAM,
		(uint8_t)(channel->decimation<<VADC_ADC_DIG_DEC_RATIO_SEL_SHIFT)))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_HW_SETTLE_DELAY,channel->hw_settle_time))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_FAST_AVG_CTL,channel->avg_samples))!=0)return r;
	return qcom_vadc_write(adc,VADC_FAST_AVG_EN,
		channel->avg_samples?VADC_FAST_AVG_EN_SET:0);
}

static int qcom_vadc_poll_eoc(qcom_spmi_vadc*adc,unsigned interval_us){
	unsigned retries=interval_us/VADC_CONV_TIME_MIN_US;
	uint8_t status;
	int r;
	if(!retries)retries=1;
	for(unsigned count=0;count<retries;count++){
		if((r=qcom_vadc_read(adc,VADC_STATUS1,&status))!=0)return r;
		if((status&VADC_STATUS1_REQ_STS_EOC_MASK)==VADC_STATUS1_EOC)return 0;
		usleep(VADC_CONV_TIME_MIN_US);
	}
	return ETIMEDOUT;
}

static void qcom_vadc_show_status(qcom_spmi_vadc*adc){
	uint8_t mode,dig,chan,req,status,enable;
	if(qcom_vadc_read(adc,VADC_MODE_CTL,&mode)||
		qcom_vadc_read(adc,VADC_ADC_DIG_PARAM,&dig)||
		qcom_vadc_read(adc,VADC_ADC_CH_SEL_CTL,&chan)||
		qcom_vadc_read(adc,VADC_CONV_REQ,&req)||
		qcom_vadc_read(adc,VADC_STATUS1,&status)||
		qcom_vadc_read(adc,VADC_EN_CTL1,&enable))return;
	log_warn("%s conversion timeout: mode=%#x en=%#x chan=%#x dig=%#x req=%#x status=%#x",
		adc->dev?adc->dev->id:"vadc",mode,enable,chan,dig,req,status);
}

static int qcom_vadc_read_result(qcom_spmi_vadc*adc,uint16_t*data){
	uint8_t buffer[2];
	int r;
	if((r=qcom_vadc_read(adc,VADC_DATA,&buffer[0]))!=0)return r;
	if((r=qcom_vadc_read(adc,(uint16_t)(VADC_DATA+1U),&buffer[1]))!=0)return r;
	*data=(uint16_t)(buffer[0]|((uint16_t)buffer[1]<<8));
	if(*data<VADC_MIN_ADC_CODE)*data=VADC_MIN_ADC_CODE;
	if(*data>VADC_MAX_ADC_CODE)*data=VADC_MAX_ADC_CODE;
	return 0;
}

static int qcom_vadc_do_conversion(qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t*result){
	unsigned timeout_us;
	int r;
	if((r=qcom_vadc_configure(adc,channel))!=0)return r;
	if(!adc->poll_eoc)completion_reinit(&adc->complete);
	if((r=qcom_vadc_write(adc,VADC_EN_CTL1,VADC_EN_CTL1_SET))!=0)return r;
	if((r=qcom_vadc_write(adc,VADC_CONV_REQ,VADC_CONV_REQ_SET))!=0)goto disable;
	timeout_us=(unsigned)(BIT(channel->avg_samples)*VADC_CONV_TIME_MIN_US*2U);
	if(adc->poll_eoc)r=qcom_vadc_poll_eoc(adc,timeout_us);
	else{
		int waited=wait_for_completion_timeout(&adc->complete,(timeout_us+999U)/1000U);
		if(waited==ENOTSUP)r=qcom_vadc_poll_eoc(adc,timeout_us);
		else if(waited!=0)r=waited;
		else r=qcom_vadc_poll_eoc(adc,VADC_CONV_TIME_MIN_US);
	}
	if(r){
		qcom_vadc_show_status(adc);
		goto disable;
	}
	r=qcom_vadc_read_result(adc,result);
disable:
	{
		int disabled=qcom_vadc_write(adc,VADC_EN_CTL1,0);
		if(!r)r=disabled;
	}
	return r;
}

int qcom_vadc_convert(qcom_spmi_vadc*adc,qcom_vadc_channel*channel,uint16_t*result){
	int r;
	if(unlikely(!adc||!channel||!result))return EINVAL;
	if((r=mutex_lock(&adc->lock))!=0)return r;
	r=qcom_vadc_do_conversion(adc,channel,result);
	mutex_unlock(&adc->lock);
	return r;
}

static int qcom_vadc_calib(const qcom_vadc_linear_graph*graph,uint16_t code,bool absolute,int64_t*value){
	int64_t scaled;
	if(unlikely(!graph||!graph->dy||!value))return EINVAL;
	scaled=(int64_t)((int32_t)code-graph->gnd)*graph->dx;
	scaled/=graph->dy;
	if(absolute)scaled+=graph->dx;
	if(scaled<0)scaled=0;
	*value=scaled;
	return 0;
}

static int qcom_vadc_scale_voltage(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value){
	const qcom_vadc_prescale*prescale;
	int64_t voltage;
	int r;
	if(channel->prescale>=ARRAY_SIZE(qcom_vadc_prescales))return EINVAL;
	prescale=&qcom_vadc_prescales[channel->prescale];
	if((r=qcom_vadc_calib(&adc->graph[channel->calibration],code,
		channel->calibration==QCOM_VADC_ABSOLUTE,&voltage))!=0)return r;
	voltage=voltage*prescale->denominator/prescale->numerator;
	*value=qcom_vadc_int(voltage);
	return 0;
}

static int qcom_vadc_scale_therm(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value){
	int64_t voltage;
	int r;
	if((r=qcom_vadc_calib(&adc->graph[channel->calibration],code,
		channel->calibration==QCOM_VADC_ABSOLUTE,&voltage))!=0)return r;
	if(channel->calibration==QCOM_VADC_ABSOLUTE)voltage/=1000;
	return qcom_vadc_map(vadc_100k_map,ARRAY_SIZE(vadc_100k_map),
		qcom_vadc_int(voltage),value);
}

static int qcom_vadc_scale_die_temp(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value){
	const qcom_vadc_prescale*prescale;
	int64_t voltage;
	int r;
	if(channel->prescale>=ARRAY_SIZE(qcom_vadc_prescales))return EINVAL;
	prescale=&qcom_vadc_prescales[channel->prescale];
	if((r=qcom_vadc_calib(&adc->graph[channel->calibration],code,
		channel->calibration==QCOM_VADC_ABSOLUTE,&voltage))!=0)return r;
	if(voltage>0)voltage=voltage*prescale->denominator/(prescale->numerator*2U);
	else voltage=0;
	*value=qcom_vadc_int(voltage-273150);
	return 0;
}

static int qcom_vadc_scale_chg_temp(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value){
	const qcom_vadc_prescale*prescale;
	int64_t voltage;
	int r;
	if(channel->prescale>=ARRAY_SIZE(qcom_vadc_prescales))return EINVAL;
	prescale=&qcom_vadc_prescales[channel->prescale];
	if((r=qcom_vadc_calib(&adc->graph[channel->calibration],code,
		channel->calibration==QCOM_VADC_ABSOLUTE,&voltage))!=0)return r;
	voltage=voltage*prescale->denominator/prescale->numerator;
	voltage=(-138890LL)*(voltage*2);
	voltage+=391750000000LL;
	*value=qcom_vadc_int(voltage/1000000);
	return 0;
}

int qcom_vadc_scale(const qcom_spmi_vadc*adc,const qcom_vadc_channel*channel,uint16_t code,int*value){
	if(unlikely(!adc||!channel||!value))return EINVAL;
	switch(channel->scale){
		case VADC_SCALE_DEFAULT:return qcom_vadc_scale_voltage(adc,channel,code,value);
		case VADC_SCALE_THERM_100K:
		case VADC_SCALE_XOTHERM:return qcom_vadc_scale_therm(adc,channel,code,value);
		case VADC_SCALE_PMIC_THERM:return qcom_vadc_scale_die_temp(adc,channel,code,value);
		case VADC_SCALE_PMI_CHG_TEMP:return qcom_vadc_scale_chg_temp(adc,channel,code,value);
		case VADC_SCALE_NONE:return ENOTSUP;
		default:return EINVAL;
	}
}

static int qcom_vadc_read_raw(adc_device*core,unsigned channel,uint32_t*value){
	qcom_spmi_vadc*adc=core?core->private:NULL;
	qcom_vadc_channel*property;
	uint16_t result;
	int r;
	if(unlikely(!adc||!value||!(property=qcom_vadc_find_channel(adc,channel))))return EINVAL;
	if((r=qcom_vadc_convert(adc,property,&result))!=0)return r;
	*value=result;
	return 0;
}

static int qcom_vadc_read_processed(adc_device*core,unsigned channel,int*value){
	qcom_spmi_vadc*adc=core?core->private:NULL;
	qcom_vadc_channel*property;
	uint16_t result;
	int r;
	if(unlikely(!adc||!value||!(property=qcom_vadc_find_channel(adc,channel))))return EINVAL;
	if((r=qcom_vadc_convert(adc,property,&result))!=0)return r;
	return qcom_vadc_scale(adc,property,result,value);
}

static int qcom_vadc_get_type(adc_device*core,unsigned channel,adc_channel_type*type){
	qcom_spmi_vadc*adc=core?core->private:NULL;
	qcom_vadc_channel*property;
	if(unlikely(!adc||!type||!(property=qcom_vadc_find_channel(adc,channel))))return EINVAL;
	*type=property->type;
	return 0;
}

const adc_ops qcom_vadc_ops={
	.read_raw=qcom_vadc_read_raw,
	.read_processed=qcom_vadc_read_processed,
	.get_type=qcom_vadc_get_type,
};

qcom_vadc_channel*qcom_vadc_find_channel(qcom_spmi_vadc*adc,unsigned channel){
	if(!adc||!adc->channels)return NULL;
	for(unsigned i=0;i<adc->channel_count;i++)
		if(adc->channels[i].channel==channel)return &adc->channels[i];
	return NULL;
}

static int qcom_vadc_parse_channel(fdt tree,int node,qcom_vadc_channel*channel){
	const qcom_vadc_channel_info*info;
	const char*label;
	uint32_t value,numerator,denominator;
	int r;
	if(fdt_getprop_u32(tree,node,"reg",0,&value)<0||value>VADC_CHAN_MAX)return EINVAL;
	info=&qcom_vadc_channels[value];
	if(!info->name)return EINVAL;
	memzero(channel,sizeof(*channel));
	channel->channel=value;
	channel->name=info->name;
	channel->type=info->type;
	channel->scale=info->scale;
	channel->prescale=info->prescale;
	channel->calibration=QCOM_VADC_ABSOLUTE;
	if((label=fdt_getprop(tree,node,"label",NULL)))channel->name=label;
	if(fdt_getprop_u32(tree,node,"qcom,decimation",0,&value)>=0){
		if((r=qcom_vadc_decimation_from_dt(value))<0)return EINVAL;
		channel->decimation=(uint8_t)r;
	}
	if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",0,&numerator)>=0){
		if(fdt_getprop_u32(tree,node,"qcom,pre-scaling",1,&denominator)<0)return EINVAL;
		if((r=qcom_vadc_prescaling_from_dt(numerator,denominator))<0)return EINVAL;
		channel->prescale=(uint8_t)r;
	}
	if(fdt_getprop_u32(tree,node,"qcom,hw-settle-time",0,&value)>=0){
		if((r=qcom_vadc_hw_settle_from_dt(value))<0)return EINVAL;
		channel->hw_settle_time=(uint8_t)r;
	}
	if(fdt_getprop_u32(tree,node,"qcom,avg-samples",0,&value)>=0){
		if((r=qcom_vadc_avg_samples_from_dt(value))<0)return EINVAL;
		channel->avg_samples=(uint8_t)r;
	}
	if(fdt_getprop(tree,node,"qcom,ratiometric",NULL))
		channel->calibration=QCOM_VADC_RATIOMETRIC;
	return 0;
}

int qcom_vadc_parse_channels(qcom_spmi_vadc*adc){
	unsigned count=0,index=0;
	fdt tree;
	int node,r;
	if(unlikely(!adc||!adc->dev||!(tree=device_get_fdt(adc->dev))))return EINVAL;
	fdt_for_each_subnode(node,tree,adc->dev->of.node)
		if(fdt_is_enabled(tree,node))count++;
	if(!count)return EINVAL;
	if(!(adc->channels=zalloc(count*sizeof(*adc->channels))))return ENOMEM;
	fdt_for_each_subnode(node,tree,adc->dev->of.node){
		if(!fdt_is_enabled(tree,node))continue;
		if((r=qcom_vadc_parse_channel(tree,node,&adc->channels[index]))!=0)goto fail;
		index++;
	}
	adc->channel_count=count;
	if(!qcom_vadc_find_channel(adc,VADC_REF_1250MV)||
		!qcom_vadc_find_channel(adc,VADC_REF_625MV)||
		!qcom_vadc_find_channel(adc,VADC_VDD_VADC)||
		!qcom_vadc_find_channel(adc,VADC_GND_REF)){
		r=ENODEV;
		goto fail;
	}
	return 0;
fail:
	free(adc->channels);
	adc->channels=NULL;
	adc->channel_count=0;
	return r;
}

int qcom_vadc_measure_ref(qcom_spmi_vadc*adc){
	qcom_vadc_channel*property;
	uint16_t read_1,read_2;
	int r;
	if(unlikely(!adc))return EINVAL;
	adc->graph[QCOM_VADC_RATIOMETRIC].dx=VADC_RATIOMETRIC_RANGE;
	adc->graph[QCOM_VADC_ABSOLUTE].dx=VADC_ABSOLUTE_RANGE_UV;
	if(!(property=qcom_vadc_find_channel(adc,VADC_REF_1250MV)))return ENODEV;
	if((r=qcom_vadc_convert(adc,property,&read_1))!=0)return r;
	if(!(property=qcom_vadc_find_channel(adc,VADC_SPARE1)))
		if(!(property=qcom_vadc_find_channel(adc,VADC_REF_625MV)))return ENODEV;
	if((r=qcom_vadc_convert(adc,property,&read_2))!=0)return r;
	if(read_1==read_2)return EINVAL;
	adc->graph[QCOM_VADC_ABSOLUTE].dy=(int32_t)read_1-(int32_t)read_2;
	adc->graph[QCOM_VADC_ABSOLUTE].gnd=read_2;
	if(!(property=qcom_vadc_find_channel(adc,VADC_VDD_VADC)))return ENODEV;
	if((r=qcom_vadc_convert(adc,property,&read_1))!=0)return r;
	if(!(property=qcom_vadc_find_channel(adc,VADC_GND_REF)))return ENODEV;
	if((r=qcom_vadc_convert(adc,property,&read_2))!=0)return r;
	if(read_1==read_2)return EINVAL;
	adc->graph[QCOM_VADC_RATIOMETRIC].dy=(int32_t)read_1-(int32_t)read_2;
	adc->graph[QCOM_VADC_RATIOMETRIC].gnd=read_2;
	return 0;
}
