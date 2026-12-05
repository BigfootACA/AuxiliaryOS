/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC ADC5 gen3 thermal monitor on the shared ADC SDAM state. */

#define TAG "qcom-adc-tm-gen3"
#include"qcom-spmi-adc-tm.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq-thread.h>
#include<kernel/soc/qcom/pmic-adc.h>

#define ADC_TM_GEN3_CONFIG_REGS      12U
#define ADC_TM_GEN3_STATUS1          0x46U
#define ADC_TM_GEN3_CONV_ERR_CLR     0x4eU
#define ADC_TM_GEN3_SID              0x4fU
#define ADC_TM_GEN3_HS               0x45U
#define ADC_TM_GEN3_HS_READY         BIT(0)
#define ADC_TM_GEN3_HS_RETRIES       150U
#define ADC_TM_GEN3_HS_DELAY_US      100U
#define ADC_TM_GEN3_TIMER_SEL        0x51U
#define ADC_TM_GEN3_MEAS_INT_DISABLE 0U
#define ADC_TM_GEN3_MEAS_INT_1S      4U
#define ADC_TM_GEN3_CHAN_CONV_REQ    BIT(7)
#define ADC_TM_GEN3_CONV_REQ         0xe5U
#define ADC_TM_GEN3_CONV_REQ_REQ     BIT(0)
#define ADC_TM_GEN3_PERPH_CH         0x50U
#define ADC_TM_GEN3_TM_HIGH_STS      0x48U
#define ADC_TM_GEN3_TM_LOW_STS       0x49U
#define ADC_TM_GEN3_TM_HIGH_STS_CLR  0x4cU
#define ADC_TM_GEN3_TM_LOW_STS_CLR   0x4dU
#define ADC_TM_GEN3_LOW_THR_INT_EN   BIT(0)
#define ADC_TM_GEN3_HIGH_THR_INT_EN  BIT(1)
#define ADC_TM_GEN3_CHANNELS         0x1000U
#define ADC_TM_GEN3_STATUS1_CONV_FAULT BIT(7)
#define ADC_TM_GEN3_CONV_ERR_CLR_REQ   BIT(0)

typedef struct qcom_pmic_adc_tm_channel_state{
	qcom_pmic_adc_tm_channel common;
	unsigned sdam;
	unsigned slot;
	bool high_thr_en;
	bool low_thr_en;
}qcom_pmic_adc_tm_channel_state;

typedef struct qcom_pmic_adc_tm{
	device*dev;
	qcom_pmic_adc_tm_ops transport;
	const qcom_pmic_adc_tm_ops*ops;
	qcom_pmic_adc_tm_channel_state*channel;
	unsigned channel_count;
	thermal_device thermal;
	irq_thread*irq[QCOM_PMIC_ADC_GEN3_MAX_SDAMS];
	void(*notify_hook)(void*,unsigned);
	void*notify_context;
}qcom_pmic_adc_tm;

void qcom_pmic_adc_tm_test_set_notify(
	void*data,void(*notify)(void*,unsigned),void*context
){
	qcom_pmic_adc_tm*tm=data;
	if(!tm)return;
	tm->notify_hook=notify;
	tm->notify_context=context;
}

static qcom_pmic_adc_tm_channel_state*qcom_pmic_adc_tm_find(
	qcom_pmic_adc_tm*tm,unsigned virtual_channel
){
	if(!tm||!tm->channel)return NULL;
	for(unsigned i=0;i<tm->channel_count;i++)
		if(tm->channel[i].common.virtual_channel==virtual_channel)
			return &tm->channel[i];
	return NULL;
}

static int qcom_pmic_adc_tm_read(
	qcom_pmic_adc_tm*tm,unsigned sdam,unsigned offset,void*data,size_t length
){
	return tm->ops->read(tm->ops->ctx,sdam,offset,data,length);
}

static int qcom_pmic_adc_tm_write(
	qcom_pmic_adc_tm*tm,unsigned sdam,unsigned offset,const void*data,size_t length
){
	return tm->ops->write(tm->ops->ctx,sdam,offset,data,length);
}

static int qcom_pmic_adc_tm_status_clear(
	qcom_pmic_adc_tm*tm,unsigned sdam,unsigned offset,const void*data,size_t length
){
	uint8_t channel=0,request=ADC_TM_GEN3_CONV_REQ_REQ;
	int r;
	if((r=qcom_pmic_adc_tm_write(tm,sdam,offset,data,length))!=0)return r;
	if((r=qcom_pmic_adc_tm_write(tm,sdam,ADC_TM_GEN3_PERPH_CH,&channel,1))!=0)return r;
	return qcom_pmic_adc_tm_write(tm,sdam,ADC_TM_GEN3_CONV_REQ,&request,1);
}

static int qcom_pmic_adc_tm_handshake(qcom_pmic_adc_tm*tm,unsigned sdam){
	uint8_t status,request;
	int r;
	for(unsigned retry=0;retry<ADC_TM_GEN3_HS_RETRIES;retry++){
		if((r=qcom_pmic_adc_tm_read(tm,sdam,ADC_TM_GEN3_HS,&status,1))!=0)
			return r;
		if(status==ADC_TM_GEN3_HS_READY){
			if((r=qcom_pmic_adc_tm_read(tm,sdam,ADC_TM_GEN3_CONV_REQ,
				&request,1))!=0)return r;
			if(!request)return 0;
		}
		usleep(ADC_TM_GEN3_HS_DELAY_US);
	}
	return ETIMEDOUT;
}

static int qcom_pmic_adc_tm_request(qcom_pmic_adc_tm*tm,unsigned sdam,unsigned slot){
	uint8_t channel=(uint8_t)(ADC_TM_GEN3_CHAN_CONV_REQ|(uint8_t)slot);
	uint8_t request=ADC_TM_GEN3_CONV_REQ_REQ;
	int r;
	if((r=qcom_pmic_adc_tm_write(tm,sdam,ADC_TM_GEN3_PERPH_CH,&channel,1))!=0)
		return r;
	return qcom_pmic_adc_tm_write(tm,sdam,ADC_TM_GEN3_CONV_REQ,&request,1);
}

static int qcom_pmic_adc_tm_disable_channel(
	qcom_pmic_adc_tm*tm,qcom_pmic_adc_tm_channel_state*channel
){
	uint8_t value;
	int r;
	channel->high_thr_en=false;
	channel->low_thr_en=false;
	if((r=qcom_pmic_adc_tm_handshake(tm,channel->sdam))!=0)return r;
	value=(uint8_t)BIT(channel->slot);
	if((r=qcom_pmic_adc_tm_write(tm,channel->sdam,ADC_TM_GEN3_TM_HIGH_STS_CLR,
		&value,1))!=0)return r;
	if((r=qcom_pmic_adc_tm_write(tm,channel->sdam,ADC_TM_GEN3_TM_LOW_STS_CLR,
		&value,1))!=0)return r;
	value=ADC_TM_GEN3_MEAS_INT_DISABLE;
	if((r=qcom_pmic_adc_tm_write(tm,channel->sdam,ADC_TM_GEN3_TIMER_SEL,
		&value,1))!=0)return r;
	return qcom_pmic_adc_tm_request(tm,channel->sdam,channel->slot);
}

static int qcom_pmic_adc_tm_configure(
	qcom_pmic_adc_tm*tm,qcom_pmic_adc_tm_channel_state*channel,int low,int high
){
	uint8_t buffer[ADC_TM_GEN3_CONFIG_REGS];
	uint16_t code;
	int r;
	if((r=qcom_pmic_adc_tm_handshake(tm,channel->sdam))!=0)return r;
	if((r=qcom_pmic_adc_tm_read(tm,channel->sdam,ADC_TM_GEN3_SID,
		buffer,sizeof(buffer)))!=0)return r;
	buffer[0]=channel->common.sid;
	buffer[1]=(uint8_t)(ADC_TM_GEN3_CHAN_CONV_REQ|channel->slot);
	buffer[2]=ADC_TM_GEN3_MEAS_INT_1S;
	buffer[3]=(uint8_t)((buffer[3]&0xc3U)|
		(channel->common.calibration<<4)|(channel->common.decimation<<2));
	buffer[4]=(uint8_t)(BIT(7)|channel->common.average);
	buffer[5]=channel->common.channel;
	buffer[6]=channel->common.settle;
	buffer[7]=0;
	channel->low_thr_en=high!=INT_MAX;
	channel->high_thr_en=low>INT_MIN;
	if(channel->low_thr_en){
		code=qcom_adc_tm_temp_res_scale(high,channel->common.raw_max?:BIT(14));
		buffer[8]=(uint8_t)code;
		buffer[9]=(uint8_t)(code>>8);
		buffer[7]|=ADC_TM_GEN3_LOW_THR_INT_EN;
	}
	if(channel->high_thr_en){
		code=qcom_adc_tm_temp_res_scale(low,channel->common.raw_max?:BIT(14));
		buffer[10]=(uint8_t)code;
		buffer[11]=(uint8_t)(code>>8);
		buffer[7]|=ADC_TM_GEN3_HIGH_THR_INT_EN;
	}
	if((r=qcom_pmic_adc_tm_write(tm,channel->sdam,ADC_TM_GEN3_SID,
		buffer,sizeof(buffer)))!=0)return r;
	return qcom_pmic_adc_tm_request(tm,channel->sdam,channel->slot);
}

static bool qcom_pmic_adc_tm_thermal_owns(thermal_device*thermal,unsigned index){
	qcom_pmic_adc_tm*tm=thermal?thermal->private:NULL;
	return qcom_pmic_adc_tm_find(tm,index)!=NULL;
}

static int qcom_pmic_adc_tm_thermal_get_temp(thermal_device*thermal,unsigned index,int*value){
	qcom_pmic_adc_tm*tm=thermal?thermal->private:NULL;
	qcom_pmic_adc_tm_channel_state*channel;
	if(unlikely(!tm||!value||!(channel=qcom_pmic_adc_tm_find(tm,index))))
		return ENODEV;
	return tm->ops->read_processed(tm->ops->ctx,channel->common.virtual_channel,value);
}

static int qcom_pmic_adc_tm_program_trips(qcom_pmic_adc_tm*tm,unsigned index,int low,int high,bool require_irq){
	qcom_pmic_adc_tm_channel_state*channel;
	int r;
	if(unlikely(!tm||!(channel=qcom_pmic_adc_tm_find(tm,index))))return ENODEV;
	if(channel->common.read_only)return require_irq?EOPNOTSUPP:0;
	if(require_irq&&!tm->irq[channel->sdam])return EOPNOTSUPP;
	if((r=tm->ops->lock(tm->ops->ctx))!=0)return r;
	r=qcom_pmic_adc_tm_configure(tm,channel,low,high);
	tm->ops->unlock(tm->ops->ctx);
	return r;
}

static int qcom_pmic_adc_tm_thermal_set_trips(thermal_device*thermal,unsigned index,int low,int high){
	return qcom_pmic_adc_tm_program_trips(thermal?thermal->private:NULL,index,low,high,true);
}

static const thermal_ops qcom_pmic_adc_tm_thermal_ops={
	.owns_channel=qcom_pmic_adc_tm_thermal_owns,
	.get_temp=qcom_pmic_adc_tm_thermal_get_temp,
	.set_trips=qcom_pmic_adc_tm_thermal_set_trips,
};

int qcom_pmic_adc_tm_irq(void*data,unsigned sdam){
	qcom_pmic_adc_tm*tm=data;
	uint8_t pending[2]={0},status=0;
	bool notify=false;
	int r;
	if(unlikely(!tm||!tm->ops||sdam>=tm->ops->sdam_count))return 0;
	if(tm->ops->lock(tm->ops->ctx))return 0;
	if((r=qcom_pmic_adc_tm_read(tm,sdam,ADC_TM_GEN3_STATUS1,&status,1))!=0)goto unlock;
	if(status&ADC_TM_GEN3_STATUS1_CONV_FAULT){
		status=ADC_TM_GEN3_CONV_ERR_CLR_REQ;
		r=qcom_pmic_adc_tm_status_clear(tm,sdam,ADC_TM_GEN3_CONV_ERR_CLR,&status,1);
		tm->ops->unlock(tm->ops->ctx);
		return r?0:1;
	}
	if((r=qcom_pmic_adc_tm_read(tm,sdam,ADC_TM_GEN3_TM_HIGH_STS,pending,2))!=0)goto unlock;
	if(!pending[0]&&!pending[1])goto unlock;
	r=qcom_pmic_adc_tm_status_clear(tm,sdam,ADC_TM_GEN3_TM_HIGH_STS_CLR,pending,2);
	tm->ops->unlock(tm->ops->ctx);
	if(r)return 0;
	for(unsigned i=0;i<tm->channel_count;i++){
		qcom_pmic_adc_tm_channel_state*channel=&tm->channel[i];
		if(channel->sdam!=sdam)continue;
		if(!((pending[0]&(uint8_t)BIT(channel->slot)&&channel->high_thr_en)||
			(pending[1]&(uint8_t)BIT(channel->slot)&&channel->low_thr_en)))continue;
		thermal_device_update(&tm->thermal);
		if(tm->notify_hook)tm->notify_hook(tm->notify_context,channel->common.virtual_channel);
		notify=true;
	}
	return notify?1:0;
unlock:
	tm->ops->unlock(tm->ops->ctx);
	return 0;
}

static int qcom_pmic_adc_tm_irq_sdam(qcom_pmic_adc_tm*tm,unsigned irq){
	for(unsigned i=0;i<tm->ops->sdam_count;i++)if(tm->ops->irq_sdam[i]==irq)return (int)i;
	return -1;
}

static irq_thread_ret qcom_pmic_adc_tm_irq_hard(unsigned irq,void*data){
	qcom_pmic_adc_tm*tm=data;
	uint8_t status,pending[2];
	int sdam=qcom_pmic_adc_tm_irq_sdam(tm,irq);
	if(sdam<0||qcom_pmic_adc_tm_read(tm,(unsigned)sdam,ADC_TM_GEN3_STATUS1,&status,1))
		return IRQ_THREAD_NONE;
	if(status&ADC_TM_GEN3_STATUS1_CONV_FAULT){
		status=ADC_TM_GEN3_CONV_ERR_CLR_REQ;
		(void)qcom_pmic_adc_tm_status_clear(tm,(unsigned)sdam,ADC_TM_GEN3_CONV_ERR_CLR,&status,1);
		return IRQ_THREAD_HANDLED;
	}
	if(qcom_pmic_adc_tm_read(tm,(unsigned)sdam,ADC_TM_GEN3_TM_HIGH_STS,pending,2))
		return IRQ_THREAD_NONE;
	return pending[0]||pending[1]?IRQ_THREAD_WAKE:IRQ_THREAD_NONE;
}

static void qcom_pmic_adc_tm_irq_thread(unsigned irq,void*data){
	qcom_pmic_adc_tm*tm=data;
	int sdam=qcom_pmic_adc_tm_irq_sdam(tm,irq);
	if(sdam>=0)(void)qcom_pmic_adc_tm_irq(tm,(unsigned)sdam);
}

int qcom_pmic_adc_tm_get_temp(void*data,unsigned channel_index,int*value){
	return qcom_pmic_adc_tm_thermal_get_temp(
		data?&((qcom_pmic_adc_tm*)data)->thermal:NULL,channel_index,value);
}

int qcom_pmic_adc_tm_set_trips(void*data,unsigned channel_index,int low,int high){
	return qcom_pmic_adc_tm_program_trips(data,channel_index,low,high,false);
}

void*qcom_pmic_adc_tm_register(
	device*dev,const qcom_pmic_adc_tm_ops*ops,
	const qcom_pmic_adc_tm_channel*channels,unsigned count
){
	qcom_pmic_adc_tm*tm;
	int r;
	if(unlikely(!dev||!ops||!ops->read||!ops->write||!ops->lock||!ops->unlock||
		!ops->read_processed||!ops->sdam_count||
		ops->sdam_count>QCOM_PMIC_ADC_GEN3_MAX_SDAMS||!channels||!count)){
		errno=EINVAL;
		return NULL;
	}
	unsigned slots=0;
	for(unsigned i=0;i<count;i++)if(!channels[i].read_only)slots++;
	if(slots>ops->sdam_count*8U-1U){
		errno=EINVAL;
		return NULL;
	}
	if(!(tm=zalloc(sizeof(*tm))))return NULL;
	if(!(tm->channel=zalloc(sizeof(*tm->channel)*count))){
		free(tm);
		return NULL;
	}
	tm->dev=dev;
	tm->transport=*ops;
	tm->ops=&tm->transport;
	tm->channel_count=count;
	slots=0;
	for(unsigned i=0;i<count;i++){
		unsigned slot=channels[i].read_only?0:++slots;
		tm->channel[i].common=channels[i];
		tm->channel[i].sdam=slot/8U;
		tm->channel[i].slot=slot%8U;
	}
	tm->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_pmic_adc_tm_thermal_ops,
		.private=tm,
		.channel_base=0,
		.channels=ADC_TM_GEN3_CHANNELS,
	};
	for(unsigned i=0;i<tm->ops->sdam_count;i++){
		if(!tm->ops->irq_sdam[i])continue;
		tm->irq[i]=irq_request_threaded(tm->ops->irq_sdam[i],
			qcom_pmic_adc_tm_irq_hard,qcom_pmic_adc_tm_irq_thread,tm,
			"qcom-adc-tm-gen3",TASK_PRIORITY_DEFAULT);
		if(!tm->irq[i]){r=errno?:ENOMEM;goto fail;}
	}
	if((r=thermal_device_register(&tm->thermal))!=0)goto fail;
	dev_info(dev,"Qualcomm ADC-TM5 gen3 (%u channel%s)",count,count==1?"":"s");
	return tm;
fail:
	for(unsigned i=0;i<QCOM_PMIC_ADC_GEN3_MAX_SDAMS;i++)if(tm->irq[i])irq_free_threaded(tm->irq[i]);
	free(tm->channel);
	free(tm);
	errno=r;
	return NULL;
}

int qcom_pmic_adc_tm_remove(void*data){
	qcom_pmic_adc_tm*tm=data;
	int r;
	if(unlikely(!tm))return EINVAL;
	if(tm->thermal.registered&&(r=thermal_device_unregister(&tm->thermal))!=0)
		return r;
	for(unsigned i=0;i<QCOM_PMIC_ADC_GEN3_MAX_SDAMS;i++)if(tm->irq[i])irq_free_threaded(tm->irq[i]);
	if((r=tm->ops->lock(tm->ops->ctx))==0){
		for(unsigned i=0;i<tm->channel_count;i++)
			if(tm->channel[i].high_thr_en||tm->channel[i].low_thr_en)
				(void)qcom_pmic_adc_tm_disable_channel(tm,&tm->channel[i]);
		tm->ops->unlock(tm->ops->ctx);
	}
	free(tm->channel);
	free(tm);
	return 0;
}
