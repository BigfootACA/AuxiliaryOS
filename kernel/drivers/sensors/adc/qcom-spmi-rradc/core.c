/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC round-robin ADC, based on Linux qcom-spmi-rradc.c. */

#define TAG "qcom-spmi-rradc"
#include"rradc.h"

const uint32_t rradc_batt_id_delays[RR_ADC_BATT_ID_DELAY_COUNT]={0,1,4,12,20,40,60,80};

const rradc_channel rradc_channels[RR_ADC_CHAN_MAX]={
	[RR_ADC_BATT_ID]={"batt_id",RR_ADC_BATT_ID_5_LSB,RR_ADC_BATT_ID_STS,6,RR_ADC_BATT_ID_TRIGGER,RR_ADC_TRIGGER_CTL},
	[RR_ADC_BATT_THERM]={"batt",RR_ADC_BATT_THERM_LSB,RR_ADC_BATT_THERM_STS,2,0,0},
	[RR_ADC_SKIN_TEMP]={"skin",RR_ADC_SKIN_TEMP_LSB,RR_ADC_AUX_THERM_STS,2,0,0},
	[RR_ADC_USBIN_I]={"usbin_i",RR_ADC_USB_IN_I_LSB,RR_ADC_USB_IN_I_STS,2,0,0},
	[RR_ADC_USBIN_V]={"usbin_v",RR_ADC_USB_IN_V_LSB,RR_ADC_USB_IN_V_STS,2,RR_ADC_USB_IN_V_TRIGGER,RR_ADC_TRIGGER_EVERY_CYCLE},
	[RR_ADC_DCIN_I]={"dcin_i",RR_ADC_DC_IN_I_LSB,RR_ADC_DC_IN_I_STS,2,0,0},
	[RR_ADC_DCIN_V]={"dcin_v",RR_ADC_DC_IN_V_LSB,RR_ADC_DC_IN_V_STS,2,0,0},
	[RR_ADC_DIE_TEMP]={"die",RR_ADC_PMI_DIE_TEMP_LSB,RR_ADC_PMI_DIE_TEMP_STS,2,RR_ADC_PMI_DIE_TEMP_TRIGGER,RR_ADC_TRIGGER_EVERY_CYCLE},
	[RR_ADC_CHG_TEMP]={"chg",RR_ADC_CHARGER_TEMP_LSB,RR_ADC_CHARGER_TEMP_STS,2,0,0},
	[RR_ADC_GPIO]={"gpio",RR_ADC_GPIO_LSB,RR_ADC_GPIO_STS,2,0,0},
};

static int rradc_address(qcom_rradc*chip,unsigned offset,size_t length,uint16_t*address){
	uint32_t end;
	if(unlikely(!chip||!address||!length))return EINVAL;
	end=(uint32_t)chip->base+offset;
	if(unlikely(end>UINT16_MAX||length>UINT16_MAX+1ULL-end))return EINVAL;
	*address=(uint16_t)end;
	return 0;
}

static int rradc_read_once(qcom_rradc*chip,unsigned offset,void*buffer,size_t length){
	uint16_t address;
	int r=0;
	if(unlikely(!buffer)||(r=rradc_address(chip,offset,length,&address))!=0)
		return r?:EINVAL;
	return spmi_read(&chip->spmi,address,buffer,length);
}

static int rradc_read_coherent(qcom_rradc*chip,unsigned offset,void*buffer,size_t length){
	uint8_t check[RR_ADC_MAX_READ];
	int r;
	if(unlikely(!buffer||!length||length>sizeof(check)))return EINVAL;
	for(unsigned retry=0;retry<RR_ADC_COHERENT_RETRIES;retry++){
		if((r=rradc_read_once(chip,offset,buffer,length))!=0||(r=rradc_read_once(chip,offset,check,length))!=0)return r;
		if(!memcmp(buffer,check,length))return 0;
	}
	dev_error(chip->dev,"incoherent ADC read at offset %#x",offset);
	return EIO;
}

int rradc_update(qcom_rradc*chip,unsigned offset,uint8_t mask,uint8_t value){
	uint16_t address;
	int r=rradc_address(chip,offset,1,&address);
	if(r)return r;
	return spmi_update_bits(&chip->spmi,address,mask,value);
}

static int rradc_ready(qcom_rradc*chip,rradc_channel_id id,bool*ready){
	const rradc_channel*channel=&rradc_channels[id];
	uint8_t status,mask=id==RR_ADC_BATT_ID?
		RR_ADC_STS_CHANNEL_STS:RR_ADC_STS_CHANNEL_READING_MASK;
	int r;
	if((r=rradc_read_once(chip,channel->status,&status,1))!=0)return r;
	*ready=!!(status&mask);
	return 0;
}

static int rradc_continuous_conversion(qcom_rradc*chip,rradc_channel_id id){
	const rradc_channel*channel=&rradc_channels[id];
	bool ready=false,continuous=false,triggered=false;
	int r=0,cleanup;
	if(unlikely(!channel->trigger_mask))return EINVAL;
	if((r=rradc_update(chip,channel->trigger,channel->trigger_mask,channel->trigger_mask))!=0)goto done;
	triggered=true;
	if((r=rradc_update(chip,RR_ADC_LOG,RR_ADC_LOG_CLR_CTRL,RR_ADC_LOG_CLR_CTRL))!=0)goto done;
	if((r=rradc_update(chip,RR_ADC_LOG,RR_ADC_LOG_CLR_CTRL,0))!=0)goto done;
	if((r=rradc_update(chip,RR_ADC_CTL,RR_ADC_CTL_CONTINUOUS_SEL,RR_ADC_CTL_CONTINUOUS_SEL))!=0)goto done;
	continuous=true;
	for(unsigned retry=0;retry<RR_ADC_READY_RETRIES;retry++){
		if((r=rradc_ready(chip,id,&ready))!=0||ready)break;
		usleep(RR_ADC_READY_DELAY_US);
	}
	if(!r&&!ready)r=ETIMEDOUT;
done:
	if(continuous){
		cleanup=rradc_update(chip,RR_ADC_CTL,RR_ADC_CTL_CONTINUOUS_SEL,0);
		if(!r&&cleanup)r=cleanup;
	}
	if(triggered){
		cleanup=rradc_update(chip,channel->trigger,channel->trigger_mask,0);
		if(!r&&cleanup)r=cleanup;
	}
	return r;
}

static int rradc_prepare_batt_id(qcom_rradc*chip){
	int r,cleanup;
	if((r=rradc_update(chip,RR_ADC_BATT_ID_CTRL,RR_ADC_BATT_ID_CTRL_CHANNEL_CONV,RR_ADC_BATT_ID_CTRL_CHANNEL_CONV))!=0)return r;
	r=rradc_continuous_conversion(chip,RR_ADC_BATT_ID);
	cleanup=rradc_update(chip,RR_ADC_BATT_ID_CTRL,RR_ADC_BATT_ID_CTRL_CHANNEL_CONV,0);
	return r?:cleanup;
}

static uint16_t rradc_get_le16(const uint8_t*buffer){
	return (uint16_t)(buffer[0]|((uint16_t)buffer[1]<<8));
}

static int rradc_convert(qcom_rradc*chip,rradc_channel_id id,uint16_t*value){
	const rradc_channel*channel;
	uint8_t buffer[6]={0};
	bool ready;
	int r;
	if(unlikely(!chip||!value||id>=RR_ADC_CHAN_MAX))return EINVAL;
	channel=&rradc_channels[id];
	if((r=mutex_lock(&chip->lock))!=0)return r;
	switch(id){
	case RR_ADC_BATT_ID:
		r=rradc_prepare_batt_id(chip);
		break;
	case RR_ADC_USBIN_V:
	case RR_ADC_DIE_TEMP:
		r=rradc_continuous_conversion(chip,id);
		break;
	default:
		r=rradc_ready(chip,id,&ready);
		if(!r&&!ready)r=ENODATA;
		break;
	}
	if(r)goto done;
	if((r=rradc_read_coherent(chip,channel->lsb,buffer,channel->size))!=0)
		goto done;
	if(id==RR_ADC_BATT_ID){
		uint16_t id5=rradc_get_le16(buffer);
		uint16_t id15=rradc_get_le16(buffer+2);
		uint16_t id150=rradc_get_le16(buffer+4);
		if(!id5&&!id15&&!id150){
			r=ENODATA;
			goto done;
		}
		if(id150<=RR_ADC_BATT_ID_RANGE){
			*value=id150;
			chip->batt_id_current_ua=150;
		}else if(id15<=RR_ADC_BATT_ID_RANGE){
			*value=id15;
			chip->batt_id_current_ua=15;
		}else{
			*value=id5;
			chip->batt_id_current_ua=5;
		}
	}else *value=rradc_get_le16(buffer);
done:
	mutex_unlock(&chip->lock);
	return r;
}

static int rradc_fab_coeff(qcom_rradc*chip,int64_t*offset,int64_t*slope){
	if(unlikely(!chip||!chip->pmic||!offset||!slope))return EINVAL;
	if(chip->pmic->subtype==PM660_SUBTYPE){
		switch(chip->pmic->fab_id){
		case PM660_FAB_ID_GF:
			*offset=RR_ADC_CHG_TEMP_660_GF_OFFSET_UV;
			*slope=RR_ADC_CHG_TEMP_660_GF_SLOPE_UV_C;
			break;
		case PM660_FAB_ID_TSMC:
			*offset=RR_ADC_CHG_TEMP_660_TSMC_OFFSET_UV;
			*slope=RR_ADC_CHG_TEMP_660_TSMC_SLOPE_UV_C;
			break;
		default:
			*offset=RR_ADC_CHG_TEMP_660_MX_OFFSET_UV;
			*slope=RR_ADC_CHG_TEMP_660_MX_SLOPE_UV_C;
			break;
		}
		return 0;
	}
	if(chip->pmic->subtype==PMI8998_SUBTYPE){
		switch(chip->pmic->fab_id){
		case PMI8998_FAB_ID_GF:
			*offset=RR_ADC_CHG_TEMP_GF_OFFSET_UV;
			*slope=RR_ADC_CHG_TEMP_GF_SLOPE_UV_C;
			return 0;
		case PMI8998_FAB_ID_SMIC:
			*offset=RR_ADC_CHG_TEMP_SMIC_OFFSET_UV;
			*slope=RR_ADC_CHG_TEMP_SMIC_SLOPE_UV_C;
			return 0;
		default:return EINVAL;
		}
	}
	return EINVAL;
}

static int rradc_result(int64_t result,int*value){
	if(result>INT_MAX||result<INT_MIN)return ERANGE;
	*value=(int)result;
	return 0;
}

static int rradc_process(qcom_rradc*chip,rradc_channel_id id,uint16_t code,int*value){
	int64_t result,uv,offset,slope;
	int r;
	switch(id){
	case RR_ADC_BATT_ID:
		if(!chip->batt_id_current_ua)return EIO;
		/* Resistance is reported in ohms. */
		result=(int64_t)code*RR_ADC_FS_VOLTAGE_MV*1000;
		result/=RR_ADC_CHAN_MSB*chip->batt_id_current_ua;
		break;
	case RR_ADC_BATT_THERM:
	case RR_ADC_SKIN_TEMP:
		result=(int64_t)code*250-273150;
		break;
	case RR_ADC_USBIN_I:
		/* Current channels are reported in microamps. */
		result=(int64_t)code*RR_ADC_CURR_USBIN_FACTOR_MILLI*
			RR_ADC_FS_VOLTAGE_MV/RR_ADC_CHAN_MSB;
		break;
	case RR_ADC_DCIN_I:
		result=(int64_t)code*RR_ADC_CURR_INPUT_FACTOR*
			RR_ADC_FS_VOLTAGE_MV/RR_ADC_CHAN_MSB;
		break;
	case RR_ADC_USBIN_V:
	case RR_ADC_DCIN_V:
		result=(int64_t)code*RR_ADC_VOLT_INPUT_FACTOR*
			RR_ADC_FS_VOLTAGE_MV*1000/RR_ADC_CHAN_MSB;
		break;
	case RR_ADC_GPIO:
		result=(int64_t)code*RR_ADC_GPIO_FS_UV/RR_ADC_CHAN_MSB;
		break;
	case RR_ADC_DIE_TEMP:
		uv=(int64_t)code*RR_ADC_TEMP_FS_VOLTAGE_NUM/
			(RR_ADC_TEMP_FS_VOLTAGE_DEN*RR_ADC_CHAN_MSB);
		result=(uv-RR_ADC_DIE_TEMP_OFFSET_UV)/
			RR_ADC_DIE_TEMP_SLOPE_UV_PER_MC+RR_ADC_TEMP_OFFSET_MC;
		break;
	case RR_ADC_CHG_TEMP:
		if((r=rradc_fab_coeff(chip,&offset,&slope))!=0)return r;
		uv=(int64_t)code*RR_ADC_TEMP_FS_VOLTAGE_NUM/
			(RR_ADC_TEMP_FS_VOLTAGE_DEN*RR_ADC_CHAN_MSB);
		result=RR_ADC_TEMP_OFFSET_MC+(offset-uv)*1000/slope;
		break;
	default:return EINVAL;
	}
	return rradc_result(result,value);
}

static int rradc_read_raw(adc_device*adc,unsigned channel,uint32_t*value){
	qcom_rradc*chip=adc?adc->private:NULL;
	uint16_t code;
	int r;
	if(unlikely(!chip||!value||channel>=RR_ADC_CHAN_MAX))return EINVAL;
	if((r=rradc_convert(chip,(rradc_channel_id)channel,&code))!=0)return r;
	*value=code;
	return 0;
}

static int rradc_read_processed(adc_device*adc,unsigned channel,int*value){
	qcom_rradc*chip=adc?adc->private:NULL;
	uint16_t code;
	int r;
	if(unlikely(!chip||!value||channel>=RR_ADC_CHAN_MAX))return EINVAL;
	if((r=rradc_convert(chip,(rradc_channel_id)channel,&code))!=0)return r;
	return rradc_process(chip,(rradc_channel_id)channel,code,value);
}

static int rradc_get_type(adc_device*adc,unsigned channel,adc_channel_type*type){
	if(unlikely(!adc||!type||channel>=RR_ADC_CHAN_MAX))return EINVAL;
	switch((rradc_channel_id)channel){
	case RR_ADC_BATT_ID:
		*type=ADC_CHANNEL_RESISTANCE;
		break;
	case RR_ADC_BATT_THERM:
	case RR_ADC_SKIN_TEMP:
	case RR_ADC_DIE_TEMP:
	case RR_ADC_CHG_TEMP:
		*type=ADC_CHANNEL_TEMPERATURE;
		break;
	case RR_ADC_USBIN_I:
	case RR_ADC_DCIN_I:
		*type=ADC_CHANNEL_CURRENT;
		break;
	case RR_ADC_USBIN_V:
	case RR_ADC_DCIN_V:
	case RR_ADC_GPIO:
		*type=ADC_CHANNEL_VOLTAGE;
		break;
	default:return EINVAL;
	}
	return 0;
}

const adc_ops rradc_ops={
	.read_raw=rradc_read_raw,
	.read_processed=rradc_read_processed,
	.get_type=rradc_get_type,
};
