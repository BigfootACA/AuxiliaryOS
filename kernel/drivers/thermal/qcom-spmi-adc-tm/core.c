/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC thermal monitor core, based on Linux mainline. */

#include"qcom-spmi-adc-tm.h"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/soc/qcom/pmic-adc.h>

#define ADC_TM_STATUS_LOW               0x0aU
#define ADC_TM_STATUS_HIGH              0x0bU
#define ADC_TM_NUM_BTM                  0x0fU
#define ADC_TM_ADC_DIG_PARAM            0x42U
#define ADC_TM_FAST_AVG_ENABLE          BIT(7)
#define ADC_TM_TIMER1                   3U
#define ADC_TM_TIMER2                   10U
#define ADC_TM_TIMER3                   4U
#define ADC_TM_ENABLE_CTL               0x46U
#define ADC_TM_ENABLE                   BIT(7)
#define ADC_TM_CONV_REQ                 0x47U
#define ADC_TM_CONV_REQ_ENABLE          BIT(7)
#define ADC_TM_CHANNEL_BASE             0x60U
#define ADC_TM_CHANNEL_REG(n)           (ADC_TM_CHANNEL_BASE+(n)*8U)
#define ADC_TM_CHANNEL_SETTLE_MASK      0x0fU
#define ADC_TM_CHANNEL_CAL_MASK         0x30U
#define ADC_TM_CHANNEL_MEAS_ENABLE      BIT(7)
#define ADC_TM_CHANNEL_HIGH_INT_ENABLE  BIT(1)
#define ADC_TM_CHANNEL_LOW_INT_ENABLE   BIT(0)

#define ADC_TM_GEN2_STATUS_LOW_CLR      0x0aU
#define ADC_TM_GEN2_STATUS_HIGH_CLR     0x0cU
#define ADC_TM_GEN2_HANDSHAKE_SET       0x0dU
#define ADC_TM_GEN2_HANDSHAKE_FLAG      BIT(0)
#define ADC_TM_GEN2_SID                 0x40U
#define ADC_TM_GEN2_CH_CTL              0x41U
#define ADC_TM_GEN2_CH_SELECT_MASK      0xe0U
#define ADC_TM_GEN2_INTERVAL_MASK       0x0cU
#define ADC_TM_GEN2_INTERVAL_1S         2U
#define ADC_TM_GEN2_CAL_MASK            0x30U
#define ADC_TM_GEN2_DECIMATION_MASK     0x0cU
#define ADC_TM_GEN2_FAST_AVG_ENABLE     BIT(7)
#define ADC_TM_GEN2_SETTLE_MASK         0x0fU
#define ADC_TM_GEN2_ENABLE_CTL          0x46U
#define ADC_TM_GEN2_ENABLE              BIT(7)
#define ADC_TM_GEN2_CONV_REQ            0x47U
#define ADC_TM_GEN2_CONV_REQ_ENABLE     BIT(7)
#define ADC_TM_GEN2_MEAS_IRQ_ENABLE     0x4dU
#define ADC_TM_GEN2_MEAS_ENABLE         BIT(7)
#define ADC_TM_GEN2_HIGH_INT_ENABLE     BIT(1)
#define ADC_TM_GEN2_LOW_INT_ENABLE      BIT(0)

static int qcom_adc_tm_read(qcom_spmi_adc_tm*tm,unsigned offset,void*data,size_t length){
	if((uint32_t)tm->base+offset+length>UINT16_MAX+1U)return ERANGE;
	return spmi_read(&tm->spmi,(uint16_t)(tm->base+offset),data,length);
}

static int qcom_adc_tm_write(qcom_spmi_adc_tm*tm,unsigned offset,const void*data,size_t length){
	if((uint32_t)tm->base+offset+length>UINT16_MAX+1U)return ERANGE;
	return spmi_write(&tm->spmi,(uint16_t)(tm->base+offset),data,length);
}

static int qcom_adc_tm_update(qcom_spmi_adc_tm*tm,unsigned offset,uint8_t mask,uint8_t value){
	if((uint32_t)tm->base+offset>UINT16_MAX)return ERANGE;
	return spmi_update_bits(&tm->spmi,(uint16_t)(tm->base+offset),mask,value);
}

static void qcom_adc_tm_put_le16(void*buffer,uint16_t value){
	uint8_t*bytes=buffer;
	bytes[0]=(uint8_t)value;
	bytes[1]=(uint8_t)(value>>8);
}

static qcom_adc_tm_channel*qcom_adc_tm_find(qcom_spmi_adc_tm*tm,unsigned channel){
	for(unsigned i=0;i<tm->channel_count;i++){
		unsigned index=tm->variant->downstream_binding?tm->channel[i].adc_channel:tm->channel[i].channel;
		if(index==channel)return &tm->channel[i];
	}
	return NULL;
}

int qcom_adc_tm_init(qcom_spmi_adc_tm*tm){
	uint8_t available;
	uint8_t buffer[4];
	int r;
	if(tm->variant->generation!=QCOM_ADC_TM_HC){
		if((r=qcom_adc_tm_read(tm,ADC_TM_NUM_BTM,&available,1))!=0)return r;
		if(!available||available>QCOM_ADC_TM_NUM_CHANNELS)return EIO;
		for(unsigned i=0;i<tm->channel_count;i++)if(tm->channel[i].channel>=available)return EINVAL;
	}
	if(tm->variant->generation==QCOM_ADC_TM5_GEN2)return 0;
	buffer[0]=tm->decimation;
	buffer[1]=(uint8_t)(tm->average|ADC_TM_FAST_AVG_ENABLE);
	if(tm->variant->generation==QCOM_ADC_TM_HC)return qcom_adc_tm_write(tm,ADC_TM_ADC_DIG_PARAM,buffer,2);
	buffer[2]=ADC_TM_TIMER1;
	buffer[3]=(uint8_t)((ADC_TM_TIMER2<<4)|ADC_TM_TIMER3);
	return qcom_adc_tm_write(tm,ADC_TM_ADC_DIG_PARAM,buffer,4);
}

static int qcom_adc_tm_enable(qcom_spmi_adc_tm*tm){
	uint8_t value=ADC_TM_ENABLE;
	int r=qcom_adc_tm_write(tm,ADC_TM_ENABLE_CTL,&value,1);
	if(r)return r;
	value=ADC_TM_CONV_REQ_ENABLE;
	return qcom_adc_tm_write(tm,ADC_TM_CONV_REQ,&value,1);
}

static int qcom_adc_tm_gen2_request(qcom_spmi_adc_tm*tm){
	uint8_t value=ADC_TM_GEN2_ENABLE;
	int r;
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_ENABLE_CTL,&value,1))!=0)return r;
	value=ADC_TM_GEN2_HANDSHAKE_FLAG;
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_HANDSHAKE_SET,&value,1))!=0)return r;
	value=ADC_TM_GEN2_CONV_REQ_ENABLE;
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_CONV_REQ,&value,1))!=0)return r;
	for(unsigned retry=0;retry<3;retry++){
		if((r=qcom_adc_tm_read(tm,ADC_TM_GEN2_HANDSHAKE_SET,&value,1))!=0)return r;
		if(!(value&ADC_TM_GEN2_HANDSHAKE_FLAG))return 0;
		usleep(100);
	}
	return ETIMEDOUT;
}

static int qcom_adc_tm_disable(qcom_adc_tm_channel*channel){
	qcom_spmi_adc_tm*tm=channel->tm;
	uint8_t value;
	int r;
	if(tm->variant->generation!=QCOM_ADC_TM5_GEN2){
		r=qcom_adc_tm_update(
			tm,
			ADC_TM_CHANNEL_REG(channel->channel)+7U,
			ADC_TM_CHANNEL_MEAS_ENABLE|ADC_TM_CHANNEL_HIGH_INT_ENABLE|ADC_TM_CHANNEL_LOW_INT_ENABLE,0
		);
		if(!r){
			channel->measurement_enabled=false;
			channel->low_threshold_enabled=false;
		}
		return r;
	}
	if((r=mutex_lock(&tm->lock))!=0)return r;
	if((r=qcom_adc_tm_read(tm,ADC_TM_GEN2_CH_CTL,&value,1))!=0)goto done;
	value=(uint8_t)((value&~ADC_TM_GEN2_CH_SELECT_MASK)|(channel->channel<<5));
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_CH_CTL,&value,1))!=0)goto done;
	value=0;
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_MEAS_IRQ_ENABLE,&value,1))!=0)goto done;
	r=qcom_adc_tm_gen2_request(tm);
	if(!r){
		channel->measurement_enabled=false;
		channel->low_threshold_enabled=false;
	}
done:
	mutex_unlock(&tm->lock);
	return r;
}

static int qcom_adc_tm_configure(qcom_adc_tm_channel*channel,int temperature){
	qcom_spmi_adc_tm*tm=channel->tm;
	uint8_t buffer[14];
	uint16_t code;
	int r;
	if(tm->variant->generation!=QCOM_ADC_TM5_GEN2){
		unsigned reg=ADC_TM_CHANNEL_REG(channel->channel);
		if((r=qcom_adc_tm_read(tm,reg,buffer,8))!=0)return r;
		buffer[0]=(uint8_t)channel->adc_channel;
		code=qcom_adc_tm5_temp_volt_scale(channel->prescale,tm->variant->full_scale,temperature);
		qcom_adc_tm_put_le16(&buffer[1],code);
		buffer[5]=1U;
		buffer[6]=(uint8_t)((buffer[6]&~(ADC_TM_CHANNEL_SETTLE_MASK|ADC_TM_CHANNEL_CAL_MASK))|channel->settle|(channel->calibration<<4));
		buffer[7]=(uint8_t)((buffer[7]&~ADC_TM_CHANNEL_HIGH_INT_ENABLE)|ADC_TM_CHANNEL_MEAS_ENABLE|ADC_TM_CHANNEL_LOW_INT_ENABLE);
		if((r=qcom_adc_tm_write(tm,reg,buffer,8))!=0)return r;
		if((r=qcom_adc_tm_enable(tm))==0){
			channel->measurement_enabled=true;
			channel->low_threshold_enabled=true;
		}
		return r;
	}
	if((r=mutex_lock(&tm->lock))!=0)return r;
	if((r=qcom_adc_tm_read(tm,ADC_TM_GEN2_SID,buffer,14))!=0)goto done;
	buffer[0]=(uint8_t)(channel->adc_channel>>8);
	buffer[1]=(uint8_t)((buffer[1]&~(ADC_TM_GEN2_CH_SELECT_MASK|ADC_TM_GEN2_INTERVAL_MASK))|(channel->channel<<5)|(ADC_TM_GEN2_INTERVAL_1S<<2));
	buffer[2]=(uint8_t)((buffer[2]&~(ADC_TM_GEN2_DECIMATION_MASK|ADC_TM_GEN2_CAL_MASK))|(channel->decimation<<2)|(channel->calibration<<4));
	buffer[3]=(uint8_t)(channel->average|ADC_TM_GEN2_FAST_AVG_ENABLE);
	buffer[4]=(uint8_t)channel->adc_channel;
	buffer[5]=(uint8_t)(channel->settle&ADC_TM_GEN2_SETTLE_MASK);
	code=qcom_adc_tm5_gen2_temp_res_scale(temperature);
	qcom_adc_tm_put_le16(&buffer[9],code);
	buffer[13]=ADC_TM_GEN2_MEAS_ENABLE|ADC_TM_GEN2_LOW_INT_ENABLE;
	if((r=qcom_adc_tm_write(tm,ADC_TM_GEN2_SID,buffer,14))!=0)goto done;
	channel->measurement_enabled=true;
	channel->low_threshold_enabled=true;
	r=qcom_adc_tm_gen2_request(tm);
done:
	mutex_unlock(&tm->lock);
	return r;
}

static int qcom_adc_tm_get_temp(thermal_device*thermal,unsigned index,int*temperature){
	qcom_spmi_adc_tm*tm=thermal->private;
	qcom_adc_tm_channel*channel;
	if(unlikely(!tm||!temperature||!(channel=qcom_adc_tm_find(tm,index))||!channel->adc))return ENODEV;
	return sensor_channel_read_scaled(channel->adc,-3,temperature);
}

static int qcom_adc_tm_set_high_trip(thermal_device*thermal,unsigned index,int temperature){
	qcom_spmi_adc_tm*tm=thermal->private;
	qcom_adc_tm_channel*channel;
	if(unlikely(!tm||!(channel=qcom_adc_tm_find(tm,index))))return ENODEV;
	if(temperature==INT_MAX)return qcom_adc_tm_disable(channel);
	return qcom_adc_tm_configure(channel,temperature);
}

const thermal_ops qcom_adc_tm_ops={
	.get_temp=qcom_adc_tm_get_temp,
	.set_high_trip=qcom_adc_tm_set_high_trip,
};

bool qcom_adc_tm_irq(unsigned irq,void*arg){
	qcom_spmi_adc_tm*tm=arg;
	uint8_t low;
	uint8_t high;
	int r;
	(void)irq;
	if(!tm)return false;
	if(tm->variant->generation==QCOM_ADC_TM5_GEN2){
		if(
			!qcom_adc_tm_read(tm,ADC_TM_GEN2_STATUS_LOW_CLR,&low,1)&&
			!qcom_adc_tm_read(tm,ADC_TM_GEN2_STATUS_HIGH_CLR,&high,1)
		){
			r=qcom_adc_tm_write(tm,ADC_TM_GEN2_STATUS_LOW_CLR,&low,1);
			if(!r)(void)qcom_adc_tm_write(tm,ADC_TM_GEN2_STATUS_HIGH_CLR,&high,1);
		}
	}else if(!qcom_adc_tm_read(tm,ADC_TM_STATUS_LOW,&low,1)){
		(void)qcom_adc_tm_read(tm,ADC_TM_STATUS_HIGH,&high,1);
	}
	// a trip was crossed: a zone without polling hears of it only here
	thermal_device_update(&tm->thermal);
	return true;
}

int qcom_adc_tm_cleanup(qcom_spmi_adc_tm*tm){
	int r;
	if(!tm)return EINVAL;
	if(tm->thermal.registered&&(r=thermal_device_unregister(&tm->thermal))!=0)return r;
	if(tm->irq_registered){
		if((r=irq_unregister_handler(tm->irq,qcom_adc_tm_irq,tm))!=0&&r!=ENOENT)
			return r;
		tm->irq_registered=false;
	}
	for(unsigned i=0;i<tm->channel_count;i++){
		qcom_adc_tm_channel*channel=&tm->channel[i];
		if((channel->measurement_enabled||channel->low_threshold_enabled)&&(r=qcom_adc_tm_disable(channel))!=0)return r;
	}
	for(unsigned i=0;i<tm->channel_count;i++){
		qcom_adc_tm_channel*channel=&tm->channel[i];
		sensor_channel_put(channel->adc);
	}
	free(tm->channel);
	tm->channel=NULL;
	tm->channel_count=0;
	return 0;
}
