// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm TSENS v0.1 ADC sensors used on MSM8916. */

#define TAG "qcom-tsens-v2"
#include"tsens.h"
#include"data-msm8916.h"

#define V0_1_SROT_ENABLE      BIT(0)
#define V0_1_INT_ENABLE       BIT(0)
#define V0_1_TRDY             BIT(0)
#define V0_1_TEMP_MASK        0x3ffU
#define V0_1_UPLOW_HIGH_SHIFT 10U
#define V0_1_UPLOW_LOW_CLEAR  BIT(20)
#define V0_1_UPLOW_HIGH_CLEAR BIT(21)
#define V0_1_STATUS_LOWER     BIT(11)
#define V0_1_STATUS_UPPER     BIT(12)

const qcom_tsens_layout tsens_v0_1_layout={
	.srot_ctrl=0x0000U,
	.tm_int_enable=0x0000U,
	.tm_uplow_threshold=0x0004U,
	.tm_sensor_status=0x0030U,
	.tm_trdy=0x005cU,
	.threshold_stride=4,
	.sensor_stride=4,
	.temp_shift=0,
	.temp_mask=V0_1_TEMP_MASK,
	.sensor_enable_shift=3,
	.sensor_enable_mask=0xffffU,
};

static inline uint32_t v0_1_tm_read(qcom_tsens*tsens,unsigned offset){
	return mmio_read32(tsens->tm+offset);
}

static inline void v0_1_tm_write(qcom_tsens*tsens,unsigned offset,uint32_t value){
	mmio_write32(tsens->tm+offset,value);
}

static int v0_1_check(size_t length,unsigned offset,size_t bytes){
	if(unlikely(offset>length||bytes>length-offset))return ERANGE;
	return 0;
}

static unsigned v0_1_status(qcom_tsens*tsens,unsigned sensor){
	return tsens->variant->layout->tm_sensor_status+
		sensor*tsens->variant->layout->sensor_stride;
}

static unsigned v0_1_threshold(qcom_tsens*tsens,unsigned sensor){
	return tsens->variant->layout->tm_uplow_threshold+
		sensor*tsens->variant->layout->threshold_stride;
}

static int tsens_v0_1_init(qcom_tsens*tsens){
	const qcom_tsens_layout*layout=tsens->variant->layout;
	uint32_t ctrl,value;
	int r;
	if((r=v0_1_check(tsens->tm_size,v0_1_status(tsens,tsens->sensor_last),4))!=0)
		return r;
	if((r=v0_1_check(tsens->tm_size,v0_1_threshold(tsens,tsens->sensor_last),4))!=0)
		return r;
	if((r=v0_1_check(tsens->tm_size,layout->tm_trdy,4))!=0)return r;
	if((r=v0_1_check(tsens->srot_size,layout->srot_ctrl,4))!=0)return r;
	ctrl=mmio_read32(tsens->srot+layout->srot_ctrl);
	if(!(ctrl&V0_1_SROT_ENABLE))return ENODEV;
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
		value=v0_1_tm_read(tsens,v0_1_threshold(tsens,id));
		value|=V0_1_UPLOW_LOW_CLEAR|V0_1_UPLOW_HIGH_CLEAR;
		v0_1_tm_write(tsens,v0_1_threshold(tsens,id),value);
	}
	v0_1_tm_write(tsens,layout->tm_int_enable,V0_1_INT_ENABLE);
	return 0;
}

static int tsens_v0_1_calibrate(qcom_tsens*tsens){
	int r;
	r=tsens_calibrate_named(tsens,TSENS_8916_CALIB_SHIFT);
	if(!r)return 0;
	if(r!=ENOENT)return r;
	return tsens_calibrate_legacy(tsens,&tsens_8916_legacy);
}

static int tsens_v0_1_get_temp(qcom_tsens*tsens,unsigned sensor,int*millidegrees){
	uint32_t value;
	int r;
	if(unlikely(!millidegrees||sensor>=TSENS_MAX_SENSORS||
		!(tsens->sensor_mask&BIT(sensor))))return EINVAL;
	for(unsigned retry=0;retry<200U;retry++){
		value=v0_1_tm_read(tsens,tsens->variant->layout->tm_trdy);
		if(value&V0_1_TRDY){
			value=v0_1_tm_read(tsens,v0_1_status(tsens,sensor));
			r=tsens_code_to_millidegrees(tsens,sensor,value&V0_1_TEMP_MASK,
				millidegrees);
			return r;
		}
		usleep(100);
	}
	return ETIMEDOUT;
}

static int tsens_v0_1_set_high_trip(
	qcom_tsens*tsens,unsigned sensor,int millidegrees
){
	uint32_t code,value;
	uintn_t flags;
	int r;
	if(unlikely(sensor>=TSENS_MAX_SENSORS||!(tsens->sensor_mask&BIT(sensor))))
		return EINVAL;
	if(millidegrees<tsens->variant->trip_min||
	   millidegrees>tsens->variant->trip_max)return ERANGE;
	if((r=tsens_millidegrees_to_code(tsens,sensor,millidegrees,&code))!=0)return r;
	flags=spinlock_lock_irqsave(&tsens->lock);
	value=v0_1_tm_read(tsens,v0_1_threshold(tsens,sensor));
	value=(value&~(V0_1_TEMP_MASK<<V0_1_UPLOW_HIGH_SHIFT))|
		((code&V0_1_TEMP_MASK)<<V0_1_UPLOW_HIGH_SHIFT);
	value&=~V0_1_UPLOW_HIGH_CLEAR;
	v0_1_tm_write(tsens,v0_1_threshold(tsens,sensor),value);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	return 0;
}

static bool tsens_v0_1_uplow_irq(qcom_tsens*tsens){
	bool handled=false;
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
		uint32_t status,value;
		status=v0_1_tm_read(tsens,v0_1_status(tsens,id));
		if(!(status&(V0_1_STATUS_LOWER|V0_1_STATUS_UPPER)))continue;
		value=v0_1_tm_read(tsens,v0_1_threshold(tsens,id));
		value|=V0_1_UPLOW_LOW_CLEAR|V0_1_UPLOW_HIGH_CLEAR;
		v0_1_tm_write(tsens,v0_1_threshold(tsens,id),value);
		dev_dbg(tsens->dev,"sensor %u threshold interrupt",id);
		handled=true;
	}
	return handled;
}

static void tsens_v0_1_disable(qcom_tsens*tsens){
	v0_1_tm_write(tsens,tsens->variant->layout->tm_int_enable,0);
}

const qcom_tsens_ops tsens_v0_1_ops={
	.init=tsens_v0_1_init,
	.calibrate=tsens_v0_1_calibrate,
	.get_temp=tsens_v0_1_get_temp,
	.set_high_trip=tsens_v0_1_set_high_trip,
	.uplow_irq=tsens_v0_1_uplow_irq,
	.disable=tsens_v0_1_disable,
};

const qcom_tsens_variant tsens_v0_1_msm8916={
	.ops=&tsens_v0_1_ops,
	.layout=&tsens_v0_1_layout,
	.hw_mask=0x37U,
	.sensors=5,
	.trip_min=-40000,
	.trip_max=120000,
};
