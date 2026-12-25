/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC5/ADC7 conversion and driver registration. */

#define TAG "qcom-spmi-adc"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"qcom-spmi-adc.h"
#include"qcom-spmi-adc-data.h"
#include<kernel/time/timer.h>
#include<kernel/connections/pinctrl.h>

static int qcom_adc_configure(qcom_spmi_adc*adc,qcom_adc_channel*channel){
	uint8_t buffer[6],request=ADC5_CONV_REQ;
	int r;
	if(adc->variant->generation==QCOM_ADC5_GEN3)
		return qcom_adc_gen3_configure(adc,channel);
	if(adc->variant->generation==QCOM_ADC7){
		if((r=qcom_adc_update(adc,ADC5_APP_SID,ADC5_APP_SID_MASK,channel->sid))!=0)return r;
		if((r=qcom_adc_read(adc,ADC5_USR_DIG_PARAM,buffer,4))!=0)return r;
	}else if((r=qcom_adc_read(adc,ADC5_USR_DIG_PARAM,buffer,6))!=0)return r;
	buffer[0]&=(uint8_t)~(ADC5_DIG_CAL_VAL|ADC5_DIG_CAL_SEL|ADC5_DIG_DEC_RATIO);
	buffer[0]|=(uint8_t)((channel->calibration_value<<6)|(channel->calibration<<4)|(channel->decimation<<2));
	buffer[1]&=(uint8_t)~ADC5_FAST_AVG_SAMPLES;
	buffer[1]|=channel->average;
	buffer[2]=channel->channel;
	buffer[3]&=(uint8_t)~ADC5_HW_SETTLE_DELAY;
	buffer[3]|=channel->settle;
	completion_reinit(&adc->complete);
	if(adc->variant->generation==QCOM_ADC7){
		if((r=qcom_adc_write(adc,ADC5_USR_DIG_PARAM,buffer,4))!=0)return r;
		return qcom_adc_write(adc,ADC5_USR_CONV_REQ,&request,1);
	}
	buffer[4]|=ADC5_USR_EN;
	buffer[5]|=ADC5_CONV_REQ;
	return qcom_adc_write(adc,ADC5_USR_DIG_PARAM,buffer,6);
}

static int qcom_adc_poll(qcom_spmi_adc*adc){
	uint8_t status;
	for(unsigned retry=0;retry<ADC5_POLL_RETRIES;retry++){
		int r=qcom_adc_read(adc,ADC5_USR_STATUS1,&status,1);
		if(r)return r;
		if(status&ADC5_USR_STATUS1_CONV_FAULT)return EIO;
		if((status&ADC5_USR_STATUS1_REQ_EOC_MASK)==ADC5_USR_STATUS1_EOC)
			return 0;
		task_msleep(ADC5_POLL_DELAY_MS);
	}
	return ETIMEDOUT;
}

static void qcom_adc_gen3_timeout(qcom_spmi_adc*adc,qcom_adc_channel*channel,const char*phase,unsigned irqs,unsigned eocs){
	uint64_t now=timer_read_milliseconds();
	uint8_t hs=0,request=0,status=0,eoc=0;
	int h,r,s,e;
	if(adc->failure_count||now<adc->timeout_warn_at)return;
	adc->timeout_warn_at=now+QCOM_ADC_TIMEOUT_WARN_MS;
	h=qcom_adc_read(adc,ADC5_GEN3_HS,&hs,1);
	r=qcom_adc_read(adc,ADC5_GEN3_CONV_REQ,&request,1);
	s=qcom_adc_read(adc,ADC5_GEN3_STATUS1,&status,1);
	e=qcom_adc_read(adc,ADC5_GEN3_EOC_STS,&eoc,1);
	log_warn("%s channel %#x %s timeout: HS=%#x(%d) REQ=%#x(%d) STATUS=%#x(%d) EOC=%#x(%d) IRQ=%u(+%u) EOC-IRQ=%u(+%u)",
		adc->dev->id,channel->virtual_channel,phase,hs,h,request,r,status,s,eoc,e,
		__atomic_load_n(&adc->irq_count,__ATOMIC_RELAXED),
		__atomic_load_n(&adc->irq_count,__ATOMIC_RELAXED)-irqs,
		__atomic_load_n(&adc->eoc_count,__ATOMIC_RELAXED),
		__atomic_load_n(&adc->eoc_count,__ATOMIC_RELAXED)-eocs);
}

static int qcom_adc_gen3_abort(qcom_spmi_adc*adc){
	int error,clear;
	error=qcom_adc_gen3_status_clear(adc,ADC5_GEN3_CONV_ERR_CLR,ADC5_GEN3_CONV_ERR_CLR_REQ);
	clear=qcom_adc_gen3_status_clear(adc,ADC5_GEN3_EOC_CLR,ADC5_GEN3_EOC_CHAN_0);
	__atomic_add_fetch(&adc->conversion_generation,1,__ATOMIC_ACQ_REL);
	completion_reinit(&adc->complete);
	return error?error:clear;
}

static int qcom_adc_gen3_wait(qcom_spmi_adc*adc,uint64_t generation){
	uint64_t elapsed,start=timer_read_milliseconds();
	int r;
	for(;;){
		if(__atomic_load_n(&adc->completed_generation,__ATOMIC_ACQUIRE)==generation)
			return 0;
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=ADC5_GEN3_CONV_TIMEOUT_MS)return ETIMEDOUT;
		r=wait_for_completion_timeout(&adc->complete,ADC5_GEN3_CONV_TIMEOUT_MS-elapsed);
		if(!r)continue;
		if(r!=ETIMEDOUT)return r;
		return __atomic_load_n(&adc->completed_generation,__ATOMIC_ACQUIRE)==generation?0:ETIMEDOUT;
	}
}

int qcom_adc_gen3_convert(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t*result){
	uint8_t data[2];
	unsigned irqs=__atomic_load_n(&adc->irq_count,__ATOMIC_RELAXED);
	unsigned eocs=__atomic_load_n(&adc->eoc_count,__ATOMIC_RELAXED);
	uint64_t generation;
	int clear,r;
	if(!adc->irq_registered)return ENOTSUP;
	if((r=qcom_adc_gen3_wait_handshake(adc))!=0){
		if(r==ETIMEDOUT){
			qcom_adc_gen3_timeout(adc,channel,"handshake",irqs,eocs);
			(void)qcom_adc_gen3_abort(adc);
		}
		return r;
	}
	if((r=qcom_adc_configure(adc,channel))!=0)return r;
	generation=__atomic_load_n(&adc->conversion_generation,__ATOMIC_ACQUIRE);
	if((r=qcom_adc_gen3_wait(adc,generation))!=0){
		if(r==ETIMEDOUT)qcom_adc_gen3_timeout(adc,channel,"EOC",irqs,eocs);
		(void)qcom_adc_gen3_abort(adc);
		return r;
	}
	r=qcom_adc_read(adc,ADC5_GEN3_CH_DATA0,data,sizeof(data));
	if(!r){
		*result=(uint16_t)(data[0]|((uint16_t)data[1]<<8));
		if(*result==ADC5_DATA_INVALID)r=EINVAL;
	}
	clear=qcom_adc_gen3_status_clear(adc,ADC5_GEN3_EOC_CLR,ADC5_GEN3_EOC_CHAN_0);
	return r?r:clear;
}

static uint64_t qcom_adc_retry_delay(qcom_spmi_adc*adc){
	unsigned shift=adc->failure_count?adc->failure_count-1U:0;
	if(shift>5U)shift=5U;
	return MIN((uint64_t)QCOM_ADC_RETRY_MIN_MS<<shift,(uint64_t)QCOM_ADC_RETRY_MAX_MS);
}

static void qcom_adc_failed(qcom_spmi_adc*adc){
	if(adc->failure_count<UINT_MAX)adc->failure_count++;
	adc->retry_at=timer_read_milliseconds()+qcom_adc_retry_delay(adc);
}

static void qcom_adc_succeeded(qcom_spmi_adc*adc){
	adc->failure_count=0;
	adc->retry_at=0;
	adc->timeout_warn_at=0;
}

int qcom_adc_convert(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t*result){
	uint8_t data[2],status;
	bool attempted=false;
	int r;
	if((r=mutex_lock(&adc->lock))!=0)return r;
	if(adc->failure_count&&timer_read_milliseconds()<adc->retry_at){
		r=ETIMEDOUT;
		goto done;
	}
	attempted=true;
	if(adc->variant->generation==QCOM_ADC5_GEN3){
		r=qcom_adc_gen3_convert(adc,channel,result);
		goto done;
	}
	if((r=qcom_adc_configure(adc,channel))!=0)goto done;
	if(adc->irq_registered){
		r=wait_for_completion_timeout(&adc->complete,adc->variant->generation==QCOM_ADC7?10U:100U);
		if(r!=0&&r!=ETIMEDOUT&&r!=ENOTSUP)goto done;
	}
	if(!adc->irq_registered||r==ETIMEDOUT||r==ENOTSUP)
		if((r=qcom_adc_poll(adc))!=0)goto done;
	if((r=qcom_adc_read(adc,ADC5_USR_STATUS1,&status,1))!=0)goto done;
	if(status&ADC5_USR_STATUS1_CONV_FAULT){
		r=EIO;
		goto done;
	}
	if((status&ADC5_USR_STATUS1_REQ_EOC_MASK)!=ADC5_USR_STATUS1_EOC)
		if((r=qcom_adc_poll(adc))!=0)goto done;
	if((r=qcom_adc_read(adc,ADC5_USR_DATA0,data,sizeof(data)))!=0)goto done;
	*result=(uint16_t)(data[0]|((uint16_t)data[1]<<8));
	if(*result==ADC5_DATA_INVALID)r=EINVAL;
done:
	if(attempted){
		if(r==ETIMEDOUT)qcom_adc_failed(adc);
		else if(!r)qcom_adc_succeeded(adc);
	}
	mutex_unlock(&adc->lock);
	return r;
}

int qcom_adc_read_raw(qcom_spmi_adc *adc, unsigned int channel,
			      uint32_t *value)
{
	qcom_adc_channel *property;
	uint16_t result;
	int r;

	if (!adc || !value)
		return EINVAL;
	property = qcom_adc_find_channel(adc, channel);
	if (!property)
		return EINVAL;
	r = qcom_adc_convert(adc, property, &result);
	if (!r)
		*value = result;
	return r;
}

int qcom_adc_scale_code(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,unsigned factor){
	const qcom_adc_prescale*prescale=&qcom_adc_prescales[channel->prescale];
	int64_t value;
	if(code>ADC5_MAX_CODE)code=0;
	value=(int64_t)code*1875000;
	value/=adc->variant->full_scale;
	value*=prescale->denominator;
	value/=(int64_t)prescale->numerator*factor;
	return value>INT_MAX?INT_MAX:(int)value;
}

int qcom_adc_scale_result(qcom_spmi_adc*adc,qcom_adc_channel*channel,uint16_t code,int*value){
	int scaled;
	switch(channel->scale){
	case QCOM_ADC_SCALE_DIE_TEMP_LITE:
	case QCOM_ADC_SCALE_SMB_TEMP_PM7:
	case QCOM_ADC_SCALE_CURRENT_RAW:
		return qcom_adc_gen3_scale_result(adc,channel,code,value);
	case QCOM_ADC_SCALE_VOLTAGE:
		*value=qcom_adc_scale_code(adc,channel,code,1);
		return 0;
	case QCOM_ADC_SCALE_THERM_100K:
		scaled=qcom_adc_scale_code(adc,channel,code,1000);
		return qcom_adc_map(qcom_adc5_100k_1875,ARRAY_SIZE(qcom_adc5_100k_1875),scaled,value);
	case QCOM_ADC_SCALE_THERM_100K_ADC7:{
		int64_t resistance;
		if(!channel->raw_max||code>=channel->raw_max)return EINVAL;
		resistance=(int64_t)code*ADC_PULLUP_OHMS/(channel->raw_max-code);
		/* Near full scale it passes what the table takes: an open thermistor stays the coldest. */
		return qcom_adc_map(qcom_adc7_100k,ARRAY_SIZE(qcom_adc7_100k),(int32_t)MIN(resistance,INT32_MAX),value);
	}
	case QCOM_ADC_SCALE_DIE_TEMP:
		*value=qcom_adc_scale_code(adc,channel,code,2)-273150;
		return 0;
	case QCOM_ADC_SCALE_DIE_TEMP_ADC7:
		scaled=qcom_adc_scale_code(adc,channel,code,1);
		return qcom_adc_map(qcom_adc7_die_temp,ARRAY_SIZE(qcom_adc7_die_temp),scaled,value);
	case QCOM_ADC_SCALE_CHG_TEMP:
		*value=377500-qcom_adc_scale_code(adc,channel,code,4);
		return 0;
	case QCOM_ADC_SCALE_SMB_TEMP:
		/* The microvolts are multiplied, not the code, which has no room for it. */
		*value=419400-(int)((int64_t)qcom_adc_scale_code(adc,channel,code,1)*100/356);
		return 0;
	case QCOM_ADC_SCALE_CHG_TEMP_PM7:{
		/* T(C) = Vadc/0.0033 - 277.12, as downstream qcom_vadc_scale_hw_pm7_chg_temp(). */
		int64_t temperature=((int64_t)30303*qcom_adc_scale_code(adc,channel,code,1)-(int64_t)27712*1000000)/100000;
		*value=temperature>0?(int)temperature:0;
		return 0;
	}
	case QCOM_ADC_SCALE_CURRENT:{
		/* Current codes are signed, as downstream qcom_vadc_scale_hw_calib_current(). */
		const qcom_adc_prescale*prescale=&qcom_adc_prescales[channel->prescale];
		int64_t current;
		if(!channel->full_scale_cur)return EINVAL;
		current=(int64_t)(int16_t)code*1875000/channel->full_scale_cur;
		current=current*prescale->denominator/prescale->numerator;
		*value=current>INT_MAX?INT_MAX:current<INT_MIN?INT_MIN:(int)current;
		return 0;
	}
	case QCOM_ADC_SCALE_MILLIVOLT:
		/* Linux reports this channel in mV; the ADC API normalizes to uV. */
		*value=qcom_adc_scale_code(adc,channel,code,1);
		return 0;
	default:return EINVAL;
	}
}

static int qcom_adc_read_processed(qcom_spmi_adc*adc,unsigned channel,int*value){
	qcom_adc_channel*property;
	uint16_t result;
	int r;
	if(unlikely(!adc||!value||!(property=qcom_adc_find_channel(adc,channel))))
		return EINVAL;
	if((r=qcom_adc_convert(adc,property,&result))!=0)return r;
	return qcom_adc_scale_result(adc,property,result,value);
}

int qcom_adc_get_type(qcom_spmi_adc*adc,unsigned channel,enum sensor_type*type){
	qcom_adc_channel*property;
	if(unlikely(!adc||!type||!(property=qcom_adc_find_channel(adc,channel))))return EINVAL;
	switch(property->scale){
	case QCOM_ADC_SCALE_VOLTAGE:
	case QCOM_ADC_SCALE_MILLIVOLT:*type=SENSOR_TYPE_VOLTAGE;break;
	case QCOM_ADC_SCALE_CURRENT:
	case QCOM_ADC_SCALE_CURRENT_RAW:*type=SENSOR_TYPE_CURRENT;break;
	default:*type=SENSOR_TYPE_TEMPERATURE;break;
	}
	return 0;
}

static int qcom_adc_sensor_read(struct sensor_device*sensor,unsigned int channel,int64_t*value){
	qcom_spmi_adc*adc=sensor?sensor->private:NULL;
	uint16_t code;
	int result,r;
	if(!adc||!value||channel>=adc->channel_count)return EINVAL;
	if((r=qcom_adc_convert(adc,&adc->channel[channel],&code))!=0)return r;
	if((r=qcom_adc_scale_result(adc,&adc->channel[channel],code,&result))!=0)return r;
	*value=adc->sensor_channels[channel].type==SENSOR_TYPE_TEMPERATURE?(int64_t)result*1000:result;
	return 0;
}

static int qcom_adc_sensor_xlate(struct sensor_device*sensor,const of_phandle_args*args,unsigned int*channel){
	qcom_spmi_adc*adc=sensor?sensor->private:NULL;
	if(!adc||!args||!channel||args->args_count!=1)return EINVAL;
	for(unsigned i=0;i<adc->channel_count;i++){
		if(adc->channel[i].virtual_channel==args->args[0]){
			*channel=i;
			return 0;
		}
	}
	return ENOENT;
}

static const struct sensor_ops qcom_adc_sensor_ops={
	.read=qcom_adc_sensor_read,
	.of_xlate=qcom_adc_sensor_xlate,
};

static int qcom_adc_sensor_register(qcom_spmi_adc*adc){
	enum sensor_type type;
	int r;
	if(!(adc->sensor_channels=zalloc(sizeof(*adc->sensor_channels)*adc->channel_count)))return ENOMEM;
	for(unsigned i=0;i<adc->channel_count;i++){
		struct sensor_channel_spec*spec=&adc->sensor_channels[i];
		if((r=qcom_adc_get_type(adc,adc->channel[i].virtual_channel,&type))!=0)return r;
		spec->type=type;
		spec->index=(uint16_t)adc->channel[i].virtual_channel;
		spec->address=adc->channel[i].virtual_channel;
		spec->label=adc->channel[i].label;
		spec->flags=SENSOR_CH_PROCESSED;
		spec->scale=(struct sensor_scale){1,1};
	}
	adc->sensor=(struct sensor_device){
		.name=adc->dev->id,.dev=adc->dev,.ops=&qcom_adc_sensor_ops,
		.channels=adc->sensor_channels,.nchannels=adc->channel_count,
		.class=SENSOR_CLASS_ADC,.private=adc,
	};
	return sensor_device_register(&adc->sensor);
}

uint16_t qcom_adc_tm5_temp_volt_scale(unsigned prescale,uint32_t full_scale_code,int temperature){
	const qcom_adc_prescale*ratio;
	int64_t voltage,code;
	if(prescale>=ARRAY_SIZE(qcom_adc_prescales)||!full_scale_code)return 0;
	ratio=&qcom_adc_prescales[prescale];
	voltage=qcom_adc_map_inverse(qcom_adc5_100k_1875,ARRAY_SIZE(qcom_adc5_100k_1875),temperature);
	code=voltage*ratio->numerator*full_scale_code;
	code/=ratio->denominator*1875;
	return (uint16_t)MIN(code,UINT16_MAX);
}

uint16_t qcom_adc_tm5_gen2_temp_res_scale(int temperature){
	return qcom_adc_tm_temp_res_scale(temperature,ADC7_RATIO_MAX);
}

uint16_t qcom_adc_tm_temp_res_scale(int temperature,uint32_t raw_max){
	int64_t resistance=qcom_adc_map_inverse(qcom_adc7_100k,ARRAY_SIZE(qcom_adc7_100k),temperature);
	return (uint16_t)(resistance*raw_max/(resistance+ADC_PULLUP_OHMS));
}

static int qcom_adc_tm_read(void*ctx,unsigned sdam,unsigned offset,void*data,size_t length){
	return qcom_adc_read_sdam(ctx,sdam,offset,data,length);
}

static int qcom_adc_tm_write(void*ctx,unsigned sdam,unsigned offset,const void*data,size_t length){
	return qcom_adc_write_sdam(ctx,sdam,offset,data,length);
}

static int qcom_adc_tm_lock(void*ctx){
	return mutex_lock(&((qcom_spmi_adc*)ctx)->lock);
}

static void qcom_adc_tm_unlock(void*ctx){
	mutex_unlock(&((qcom_spmi_adc*)ctx)->lock);
}

static int qcom_adc_tm_scale(void*ctx,unsigned virtual_channel,int*value){
	qcom_spmi_adc*adc=ctx;
	return qcom_adc_read_processed(adc,virtual_channel,value);
}

static int qcom_adc_tm_init(qcom_spmi_adc*adc){
	static const qcom_pmic_adc_tm_ops ops={
		.read=qcom_adc_tm_read,.write=qcom_adc_tm_write,
		.lock=qcom_adc_tm_lock,.unlock=qcom_adc_tm_unlock,
		.read_processed=qcom_adc_tm_scale,
	};
	qcom_pmic_adc_tm_channel*channels;
	qcom_pmic_adc_tm_ops local=ops;
	unsigned count=0,index=0;
	if(adc->variant->generation!=QCOM_ADC5_GEN3)return 0;
	for(unsigned i=0;i<adc->channel_count;i++)if(adc->channel[i].tm)count++;
	if(!count)return 0;
	if(!(channels=zalloc(sizeof(*channels)*count)))return ENOMEM;
	for(unsigned i=0;i<adc->channel_count;i++){
		qcom_adc_channel*channel=&adc->channel[i];
		if(!channel->tm)continue;
		channels[index++]=(qcom_pmic_adc_tm_channel){
			.virtual_channel=channel->virtual_channel,
			.sid=channel->sid,.channel=channel->channel,
			.calibration=channel->calibration,
			.decimation=channel->decimation,
			.average=channel->average,.settle=channel->settle,
			.raw_max=channel->raw_max,.read_only=channel->tm_iio,
		};
	}
	local.ctx=adc;
	local.sdam_count=adc->base_count;
	for(unsigned i=0;i<adc->base_count;i++)local.irq_sdam[i]=adc->irq_sdam[i];
	adc->tm=qcom_pmic_adc_tm_register(adc->dev,&local,channels,count);
	free(channels);
	return adc->tm?0:(errno?:ENOMEM);
}

static bool qcom_adc_irq(unsigned irq,void*arg){
	qcom_spmi_adc*adc=arg;
	uint8_t status,eoc;
	unsigned sdam=0;
	if(!adc)return false;
	if(adc->variant->generation==QCOM_ADC5_GEN3){
		uint64_t generation=__atomic_load_n(&adc->conversion_generation,__ATOMIC_ACQUIRE);
		if(adc->irq_sdam[1]&&irq==adc->irq_sdam[1])sdam=1;
		if(sdam)return true;
		__atomic_add_fetch(&adc->irq_count,1U,__ATOMIC_RELAXED);
		if(qcom_adc_read(adc,ADC5_GEN3_STATUS1,&status,1)!=0||qcom_adc_read(adc,ADC5_GEN3_EOC_STS,&eoc,1)!=0)return true;
		if(status&ADC5_GEN3_STATUS1_CONV_FAULT){
			(void)qcom_adc_gen3_status_clear(adc,ADC5_GEN3_CONV_ERR_CLR,ADC5_GEN3_CONV_ERR_CLR_REQ);
			return true;
		}
		if(eoc&ADC5_GEN3_EOC_CHAN_0){
			__atomic_add_fetch(&adc->eoc_count,1U,__ATOMIC_RELAXED);
			if(generation==__atomic_load_n(&adc->conversion_generation,__ATOMIC_ACQUIRE)){
				__atomic_store_n(&adc->completed_generation,generation,__ATOMIC_RELEASE);
				complete(&adc->complete);
			}
		}
		return true;
	}
	complete(&adc->complete);
	return true;
}

static int qcom_adc_cleanup(qcom_spmi_adc*adc){
	int r;
	if(!adc)return 0;
	if(adc->tm){
		if((r=qcom_pmic_adc_tm_remove(adc->tm))!=0)return r;
		adc->tm=NULL;
	}
	sensor_device_unregister(&adc->sensor);
	free(adc->sensor_channels);
	adc->sensor_channels=NULL;
	if(adc->irq_registered&&adc->variant->generation!=QCOM_ADC5_GEN3){
		irq_disable(adc->irq);
		irq_unregister_handler(adc->irq,qcom_adc_irq,adc);
	}
	for(unsigned i=0;i<ADC5_GEN3_MAX_SDAMS;i++){
		if(!adc->irq_sdam_registered[i])continue;
		irq_disable(adc->irq_sdam[i]);
		(void)irq_unregister_handler(adc->irq_sdam[i],qcom_adc_irq,adc);
		adc->irq_sdam_registered[i]=false;
	}
	adc->irq_registered=false;
	free(adc->channel);
	adc->channel=NULL;
	adc->channel_count=0;
	return 0;
}

int qcom_adc_probe(device*dev){
	qcom_spmi_adc*adc;
	fdt tree;
	uint32_t base,range;
	unsigned base_count;
	irq_type type;
	bool has_irq;
	int r,count;
	if(unlikely(!dev||!(adc=dev->data)||!dev->of.match||!(adc->variant=dev->of.match->data)))RET(ENODEV);
	adc->dev=dev;
	if((count=of_count_u32(&dev->of,"reg"))<=0)RET(EINVAL);
	if(adc->variant->generation==QCOM_ADC5_GEN3){
		if(count>(int)ADC5_GEN3_MAX_SDAMS)RET(EINVAL);
		base_count=(unsigned)count;
	}else{
		if(count!=1&&(!adc->variant->downstream_enums||count!=2))RET(EINVAL);
		base_count=1;
		if(count==2){
			if(of_read_u32_index(&dev->of,"reg",1,&range)!=0||range<ADC5_USR_DATA0+2U)RET(EINVAL);
		}
	}
	adc->base_count=base_count;
	/*
	 * Linux's driver core selects the "default" pin state before probe.
	 * A thermistor wired to a PMIC GPIO is described there with a
	 * high-impedance bias; without it the GPIO's pull skews the divider.
	 */
	if((r=pinctrl_apply_default(dev))!=0)return r;
	for(unsigned i=0;i<base_count;i++){
		if(
			of_read_u32_index(&dev->of,"reg",(int)i,&base)!=0||
			base>UINT16_MAX-(adc->variant->generation==QCOM_ADC5_GEN3?ADC5_GEN3_CONV_REQ:ADC5_USR_DATA0+1U)
			)RET(EINVAL);
		adc->base[i]=(uint16_t)base;
	}
	if((r=spmi_device_init(dev,&adc->spmi))!=0)return r;
	mutex_init(&adc->lock,"qcom-spmi-adc");
	completion_init(&adc->complete,"qcom-spmi-adc-eoc");
	if((r=qcom_adc_parse_channels(adc))!=0)goto fail;
	tree=device_get_fdt(dev);
	has_irq=tree&&(fdt_getprop(tree,dev->of.node,"interrupts",NULL)||
		fdt_getprop(tree,dev->of.node,"interrupts-extended",NULL));
	if(adc->variant->generation==QCOM_ADC5_GEN3){
		for(unsigned i=0;i<adc->base_count;i++){
			unsigned irq;
			irq_type base_type;
			if((r=of_irq_get(&dev->of,(int)i,&irq,&base_type))!=0)goto fail;
			if(!i)adc->irq=irq,type=base_type;
			adc->irq_sdam[i]=irq;
			if(base_type!=IRQ_TYPE_NONE&&
				(r=irq_set_type(irq,base_type))!=0&&r!=ENOTSUP)goto fail;
			if((r=irq_register(irq,qcom_adc_irq,adc,"qcom-spmi-adc"))!=0)
				goto fail;
			adc->irq_sdam_registered[i]=true;
			irq_enable(irq);
		}
		adc->irq_registered=true;
	}else{
		r=of_irq_get(&dev->of,0,&adc->irq,&type);
		if(r&&has_irq)goto fail;
		if(r==0){
			if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(adc->irq,type))!=0&&r!=ENOTSUP)goto fail;
			if((r=irq_register(adc->irq,qcom_adc_irq,adc,"qcom-spmi-adc"))!=0)
				goto fail;
			adc->irq_registered=true;
			irq_enable(adc->irq);
		}
	}
	if((r=qcom_adc_sensor_register(adc))!=0)goto fail;
	if((r=qcom_adc_tm_init(adc))!=0)goto fail;
	dev_info(
		dev,
		"Qualcomm PMIC ADC%s (%u configured channel%s, %s EOC)",
		adc->variant->generation==QCOM_ADC5_GEN3?"5 gen3":
		adc->variant->generation==QCOM_ADC7?"7":
		adc->variant->generation==QCOM_ADC5_REV2?" rev2":"5",
		adc->channel_count,adc->channel_count==1?"":"s",
		adc->irq_registered?"IRQ":"polled"
	);
	return 0;
fail:
	(void)qcom_adc_cleanup(adc);
	return r;
}

int qcom_adc_remove(device*dev){
	qcom_spmi_adc*adc=dev?dev->data:NULL;
	int r;
	if(unlikely(!adc))return EINVAL;
	if((r=qcom_adc_cleanup(adc))!=0)return r;
	adc->base_count=0;
	memzero(adc->base,sizeof(adc->base));
	return 0;
}

#endif
static of_match qcom_adc_matches[]={
	OF_MATCH("qcom,spmi-adc5",&adc5_variant),
	OF_MATCH("qcom,spmi-adc7",&adc7_variant),
	OF_MATCH("qcom,spmi-adc-rev2",&adc5_rev2_variant),
	OF_MATCH("qcom,spmi-adc5-gen3",&adc5_gen3_variant),
	OF_MATCH("qcom,qpnp-vadc-hc",&qpnp_vadc_hc_variant),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_adc_acpi,qcom_adc_matches,false);
#else
extern const struct driver_acpi_ops qcom_adc_acpi;

static driver qcom_adc_driver={
	.acpi=&qcom_adc_acpi,
	.id="qcom-spmi-adc",
	.name="Qualcomm SPMI PMIC ADC5/ADC7",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_spmi_adc),
	.probe=qcom_adc_probe,
	.remove=qcom_adc_remove,
	.of=qcom_adc_matches,
	.features={.irq=true},
};
REGISTER_DRIVER(qcom_adc_driver);
#endif
