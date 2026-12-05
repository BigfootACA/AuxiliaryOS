/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm TSENS v2, based on Linux drivers/thermal/qcom/tsens*.c. */

#define TAG "qcom-tsens-v2"
#include"tsens.h"

/* SROT registers. */
#define TSENS_SROT_HW_VERSION             0x0000U
#define TSENS_SROT_MEASURE_PERIOD         0x0008U
#define TSENS_SROT_CONVERSION(id)         (0x0060U+(id)*4U)
#define TSENS_SROT_CTRL_ENABLE            BIT(0)
#define TSENS_SROT_CTRL_SW_RESET          BIT(1)
#define TSENS_SROT_CTRL_SENSOR_EN_MASK    (0xffffU<<TSENS_SROT_CTRL_SENSOR_EN_SHIFT)
#define TSENS_SROT_CTRL_RESULT_TEMP       BIT(21)
#define TSENS_SROT_CONVERSION_SHIFT       (3U<<23)
#define TSENS_SROT_CONVERSION_SLOPE_MASK  (0x1fffU<<10)
#define TSENS_SROT_CONVERSION_CZERO_MASK  0x03ffU
#define TSENS_SROT_SLOPE_DEFAULT          0x0cd0U
#define TSENS_SROT_CZERO_DEFAULT          0x016aU
#define TSENS_TWO_POINT_SHIFTED_GAIN      921600U
#define TSENS_ONE_POINT_CZERO_CONST       94U

/* TM registers. */
#define TSENS_TM_INT_ENABLE               0x0004U
#define TSENS_TM_UPLOW_STATUS             0x0008U
#define TSENS_TM_UPLOW_CLEAR              0x000cU
#define TSENS_TM_UPLOW_MASK               0x0010U
#define TSENS_TM_CRITICAL_STATUS          0x0014U
#define TSENS_TM_CRITICAL_CLEAR           0x0018U
#define TSENS_TM_CRITICAL_MASK            0x001cU
#define TSENS_TM_UPLOW_THRESHOLD(id)      (0x0020U+(id)*4U)
#define TSENS_TM_CRITICAL_THRESHOLD(id)   (0x0060U+(id)*4U)
#define TSENS_TM_SENSOR_STATUS(id)        (0x00a0U+(id)*4U)
#define TSENS_TM_WDOG_LOG                 0x013cU
#define TSENS_TM_INT_ALL                  0x7U
#define TSENS_TM_VALID                    BIT(21)
#define TSENS_TM_TEMP_MASK                0x0fffU
#define TSENS_TM_LOW_MASK(ids)            ((ids)&0xffffU)
#define TSENS_TM_UP_MASK(ids)             (((ids)&0xffffU)<<16)
#define TSENS_TM_WDOG_BARK                BIT(31)
#define TSENS_TM_CC_MON                   BIT(30)

#define TSENS_TRIP_MIN_GENERIC            (-40000)
#define TSENS_TRIP_MAX_GENERIC            120000
#define TSENS_TRIP_MIN_IPQ                0
#define TSENS_TRIP_MAX_IPQ                204000

enum tsens_calibration_mode{
	TSENS_CALIB_NONE=0,
	TSENS_CALIB_ONE_POINT_2=2,
	TSENS_CALIB_TWO_POINT=3,
};

const qcom_tsens_variant tsens_v2_generic={
	.trip_min=TSENS_TRIP_MIN_GENERIC,
	.trip_max=TSENS_TRIP_MAX_GENERIC,
};
const qcom_tsens_variant tsens_v2_ipq8074={
	.trip_min=TSENS_TRIP_MIN_IPQ,
	.trip_max=TSENS_TRIP_MAX_IPQ,
	.combined=true,
};
const qcom_tsens_variant tsens_v2_ipq5332={
	.sensor_base=11,
	.sensors=5,
	.trip_min=TSENS_TRIP_MIN_IPQ,
	.trip_max=TSENS_TRIP_MAX_IPQ,
	.combined=true,
	.no_rpm=true,
};
const qcom_tsens_variant tsens_v2_ipq5424={
	.sensor_base=9,
	.sensors=7,
	.trip_min=TSENS_TRIP_MIN_IPQ,
	.trip_max=TSENS_TRIP_MAX_IPQ,
	.combined=true,
	.no_rpm=true,
};

static inline uint32_t tsens_tm_read(qcom_tsens*tsens,unsigned offset){
	return mmio_read32(tsens->tm+offset);
}

static inline void tsens_tm_write(qcom_tsens*tsens,unsigned offset,uint32_t value){
#ifdef CONFIG_FULL_SELFTEST
	if(tsens->test_tm_write){
		tsens->test_tm_write(tsens,offset,value);
		return;
	}
#endif
	mmio_write32(tsens->tm+offset,value);
}

static inline uint32_t tsens_srot_read(qcom_tsens*tsens,unsigned offset){
	return mmio_read32(tsens->srot+offset);
}

static inline void tsens_srot_write(qcom_tsens*tsens,unsigned offset,uint32_t value){
	mmio_write32(tsens->srot+offset,value);
}

static int tsens_check_resource(size_t length,unsigned offset,size_t bytes){
	if(unlikely(offset>length||bytes>length-offset))return ERANGE;
	return 0;
}

static int tsens_read_temperature(
	thermal_device*thermal,unsigned channel,int*millidegrees
){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	uint32_t value=0;
	int32_t signed_value;
	if(unlikely(!tsens||!millidegrees||channel<tsens->sensor_base||channel>=tsens->sensor_base+tsens->sensors))return EINVAL;
	for(unsigned retry=0;retry<200U;retry++){
		value=tsens_tm_read(tsens,TSENS_TM_SENSOR_STATUS(channel));
		if(value&TSENS_TM_VALID)break;
		usleep(100);
	}
	if(!(value&TSENS_TM_VALID))return ETIMEDOUT;
	value&=TSENS_TM_TEMP_MASK;
	signed_value=(value&BIT(11))?(int32_t)(value|~TSENS_TM_TEMP_MASK):
		(int32_t)value;
	*millidegrees=signed_value*100;
	return 0;
}

static int tsens_set_high_trip(
	thermal_device*thermal,unsigned channel,int millidegrees
){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	uint32_t value,bit;
	uintn_t flags;
	int decicelsius;
	if(unlikely(!tsens||channel<tsens->sensor_base||channel>=tsens->sensor_base+tsens->sensors))return EINVAL;
	/* A trip outside what the hardware can hold arms its nearest threshold, which the zone poll then re-evaluates. */
	millidegrees=MIN(MAX(millidegrees,tsens->variant->trip_min),tsens->variant->trip_max);
	decicelsius=millidegrees/100;
	bit=(uint32_t)BIT(channel);
	flags=spinlock_lock_irqsave(&tsens->lock);
	value=tsens_tm_read(tsens,TSENS_TM_UPLOW_THRESHOLD(channel));
	value=(value&TSENS_TM_TEMP_MASK)|
		(((uint32_t)decicelsius&TSENS_TM_TEMP_MASK)<<12);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_THRESHOLD(channel),value);
	value=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK)&~TSENS_TM_UP_MASK(bit);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,value);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	return 0;
}

static void tsens_clear_uplow(qcom_tsens*tsens,uint32_t bits);

static int tsens_set_trips(thermal_device*thermal,unsigned channel,int low,int high){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	uint32_t value,mask,bit;
	uintn_t flags;
	bool arm_low,arm_high;
	if(unlikely(!tsens||channel<tsens->sensor_base||channel>=tsens->sensor_base+tsens->sensors))return EINVAL;
	arm_low=low>=tsens->variant->trip_min&&low<=tsens->variant->trip_max;
	arm_high=high>=tsens->variant->trip_min&&high<=tsens->variant->trip_max;
	bit=(uint32_t)BIT(channel);
	flags=spinlock_lock_irqsave(&tsens->lock);
	value=tsens_tm_read(tsens,TSENS_TM_UPLOW_THRESHOLD(channel));
	mask=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK)|TSENS_TM_LOW_MASK(bit)|TSENS_TM_UP_MASK(bit);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask);
	tsens_clear_uplow(tsens,TSENS_TM_LOW_MASK(bit)|TSENS_TM_UP_MASK(bit));
	/* Round toward the samples that can cause each state change. */
	if(arm_low){
		int dc=low/100-(low%100<0);
		value=(value&~TSENS_TM_TEMP_MASK)|((uint32_t)dc&TSENS_TM_TEMP_MASK);
		mask&=~TSENS_TM_LOW_MASK(bit);
	}
	if(arm_high){
		int dc=high/100+(high%100>0);
		value=(value&~(TSENS_TM_TEMP_MASK<<12))|(((uint32_t)dc&TSENS_TM_TEMP_MASK)<<12);
		mask&=~TSENS_TM_UP_MASK(bit);
	}
	tsens_tm_write(tsens,TSENS_TM_UPLOW_THRESHOLD(channel),value);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	return (low!=INT_MIN&&!arm_low)||(high!=INT_MAX&&!arm_high)?EOPNOTSUPP:0;
}

const thermal_ops tsens_thermal_ops={
	.get_temp=tsens_read_temperature,
	.set_high_trip=tsens_set_high_trip,
	.set_trips=tsens_set_trips,
};

static void tsens_clear_uplow(qcom_tsens*tsens,uint32_t bits){
	if(!bits)return;
	tsens_tm_write(tsens,TSENS_TM_UPLOW_CLEAR,bits);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_CLEAR,0);
}

static void tsens_clear_critical(qcom_tsens*tsens,uint32_t bits){
	if(!bits)return;
	tsens_tm_write(tsens,TSENS_TM_CRITICAL_CLEAR,bits);
	tsens_tm_write(tsens,TSENS_TM_CRITICAL_CLEAR,0);
}

static bool tsens_handle_uplow(qcom_tsens*tsens){
	uint32_t status,mask,pending;
	bool handled=false;
	status=tsens_tm_read(tsens,TSENS_TM_UPLOW_STATUS);
	mask=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK);
	pending=status&~mask&
		(TSENS_TM_LOW_MASK(tsens->sensor_mask)|TSENS_TM_UP_MASK(tsens->sensor_mask));
	if(!pending)return false;
	/* The local thermal API exposes one-shot high trips.  Mask a violated
	* threshold until its consumer installs the next trip, avoiding a level
	* interrupt storm while the temperature remains outside the limit. */
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask|pending);
	tsens_clear_uplow(tsens,pending);
	for(unsigned id=tsens->sensor_base;id<tsens->sensor_base+tsens->sensors;id++){
		uint32_t bit=(uint32_t)BIT(id);
		if(!(pending&(bit|(bit<<16))))continue;
		dev_dbg(tsens->dev,"sensor %u threshold interrupt%s%s",id,pending&(bit<<16)?" upper":"",pending&bit?" lower":"");
		handled=true;
	}
	return handled;
}

static bool tsens_handle_critical(qcom_tsens*tsens){
	uint32_t status,mask,pending,clear=0;
	bool handled=false;
	status=tsens_tm_read(tsens,TSENS_TM_CRITICAL_STATUS);
	mask=tsens_tm_read(tsens,TSENS_TM_CRITICAL_MASK);
	pending=status&~mask&tsens->sensor_mask;
	if(pending){
		tsens_tm_write(tsens,TSENS_TM_CRITICAL_MASK,mask|pending);
		clear|=pending;
		for(unsigned id=tsens->sensor_base;id<tsens->sensor_base+tsens->sensors;id++)
			if(pending&BIT(id))
				dev_err(tsens->dev,"sensor %u critical temperature interrupt",id);
		handled=true;
	}
	if(tsens->watchdog&&(status&TSENS_TM_WDOG_BARK)){
		uint32_t count=tsens_tm_read(tsens,TSENS_TM_WDOG_LOG)&0xffU;
		clear|=TSENS_TM_WDOG_BARK;
		dev_warn(tsens->dev,"TSENS watchdog bark (count %u)",count);
		handled=true;
	}
	if(clear)tsens_clear_critical(tsens,clear);
	return handled;
}

bool tsens_uplow_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!tsens)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	handled=tsens_handle_uplow(tsens);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

bool tsens_critical_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!tsens)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	handled=tsens_handle_critical(tsens);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

bool tsens_combined_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!tsens)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	handled=tsens_handle_critical(tsens);
	handled=tsens_handle_uplow(tsens)||handled;
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

static int tsens_irq_index(qcom_tsens*tsens,const char*name,const char*alias,unsigned*result){
	fdt tree=of_node_get_fdt(&tsens->dev->of);
	int index;
	if(unlikely(!tree||!name||!result))return EINVAL;
	index=fdt_stringlist_search(tree,tsens->dev->of.node,"interrupt-names",name);
	if(index<0&&alias)index=fdt_stringlist_search(tree,tsens->dev->of.node,"interrupt-names",alias);
	if(index<0)return index==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	*result=(unsigned)index;
	return 0;
}

int tsens_register_one_irq(
	qcom_tsens*tsens,unsigned slot,const char*name,const char*alias,irq_handler handler
){
	irq_type type;
	unsigned index;
	int r;
	if(unlikely(slot>=ARRAY_SIZE(tsens->irq)))return EINVAL;
	if((r=tsens_irq_index(tsens,name,alias,&index))!=0)return r;
	if((r=of_irq_get(&tsens->dev->of,(int)index,&tsens->irq[slot],&type))!=0)return r;
	if((r=irq_register(tsens->irq[slot],handler,tsens,name))!=0)return r;
	tsens->irq_registered[slot]=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(tsens->irq[slot],type))!=0){
		int cleanup=irq_unregister_handler(tsens->irq[slot],handler,tsens);
		if(cleanup&&cleanup!=ENOENT)return cleanup;
		tsens->irq_registered[slot]=false;
		return r;
	}
	irq_enable(tsens->irq[slot]);
	tsens->irq_count=MAX(tsens->irq_count,slot+1U);
	return 0;
}

static int tsens_calibrate(qcom_tsens*tsens){
	uint32_t mode,base0,base1,offset,slope,czero,value;
	char name[32];
	int r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"mode",&mode))!=0)return r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"base0",&base0))!=0)return r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"base1",&base1))!=0)return r;
	if(mode==TSENS_CALIB_TWO_POINT&&base1<=base0)return ERANGE;
	for(unsigned id=tsens->sensor_base;id<tsens->sensor_base+tsens->sensors;id++){
		snprintf(name,sizeof(name),"tsens_sens%u_off",id);
		if((r=nvmem_cell_read_variable_le_u32(tsens->dev,name,&offset))!=0)
			return r;
		slope=TSENS_SROT_SLOPE_DEFAULT,czero=TSENS_SROT_CZERO_DEFAULT;
		switch(mode){
		case TSENS_CALIB_TWO_POINT:
			slope=TSENS_TWO_POINT_SHIFTED_GAIN/(base1-base0);
			czero=base0+offset-(base1-base0)/3U;
			break;
		case TSENS_CALIB_ONE_POINT_2:
			czero=base0+offset-TSENS_ONE_POINT_CZERO_CONST;
			break;
		default:
			break;
		}
		if(slope>0x1fffU||czero>0x03ffU)return ERANGE;
		value=TSENS_SROT_CONVERSION_SHIFT|
			((slope<<10)&TSENS_SROT_CONVERSION_SLOPE_MASK)|
			(czero&TSENS_SROT_CONVERSION_CZERO_MASK);
		tsens_srot_write(tsens,TSENS_SROT_CONVERSION(id),value);
	}
	return 0;
}

static int tsens_initialize_no_rpm(qcom_tsens*tsens){
	uint32_t ctrl;
	int r;
	if((r=tsens_check_resource(tsens->srot_size,TSENS_SROT_CONVERSION(tsens->sensor_base+tsens->sensors-1U),4))!=0)
		return r;
	ctrl=tsens_srot_read(tsens,TSENS_SROT_CTRL);
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl|TSENS_SROT_CTRL_SW_RESET);
	tsens_srot_write(tsens,TSENS_SROT_MEASURE_PERIOD,1);
	ctrl&=~(TSENS_SROT_CTRL_SENSOR_EN_MASK|TSENS_SROT_CTRL_SW_RESET);
	ctrl|=(tsens->sensor_mask<<TSENS_SROT_CTRL_SENSOR_EN_SHIFT)&
		TSENS_SROT_CTRL_SENSOR_EN_MASK;
	ctrl|=TSENS_SROT_CTRL_RESULT_TEMP;
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl);
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl|TSENS_SROT_CTRL_ENABLE);
	r=tsens_calibrate(tsens);
	if(r)tsens_srot_write(tsens,TSENS_SROT_CTRL,(ctrl&~TSENS_SROT_CTRL_ENABLE)|TSENS_SROT_CTRL_SW_RESET);
	return r;
}

int tsens_prepare_hardware(qcom_tsens*tsens){
	uint32_t version,mask;
	int r;
	if((r=tsens_check_resource(tsens->tm_size,TSENS_TM_SENSOR_STATUS(tsens->sensor_base+tsens->sensors-1U),4))!=0)return r;
	if((r=tsens_check_resource(tsens->srot_size,TSENS_SROT_CTRL,4))!=0)return r;
	version=tsens_srot_read(tsens,TSENS_SROT_HW_VERSION);
	tsens->version_major=(uint8_t)(version>>28);
	tsens->version_minor=(uint16_t)((version>>16)&0x0fffU);
	if(tsens->variant->no_rpm){
		if((r=tsens_initialize_no_rpm(tsens))!=0)return r;
	}else if(!(tsens_srot_read(tsens,TSENS_SROT_CTRL)&TSENS_SROT_CTRL_ENABLE))
		return ENODEV;
	mask=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK)|
		TSENS_TM_LOW_MASK(tsens->sensor_mask)|TSENS_TM_UP_MASK(tsens->sensor_mask);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask);
	tsens_clear_uplow(tsens,TSENS_TM_LOW_MASK(tsens->sensor_mask)|TSENS_TM_UP_MASK(tsens->sensor_mask));
	mask=tsens_tm_read(tsens,TSENS_TM_CRITICAL_MASK)|tsens->sensor_mask;
	tsens_tm_write(tsens,TSENS_TM_CRITICAL_MASK,mask);
	tsens_clear_critical(tsens,tsens->sensor_mask);
	if(tsens->version_major==2U&&tsens->version_minor>2U&&tsens_check_resource(tsens->tm_size,TSENS_TM_WDOG_LOG,4)==0){
		tsens->watchdog=true;
		mask=tsens_tm_read(tsens,TSENS_TM_CRITICAL_MASK);
		mask=(mask&~TSENS_TM_WDOG_BARK)|TSENS_TM_CC_MON;
		tsens_tm_write(tsens,TSENS_TM_CRITICAL_MASK,mask);
	}
	tsens_tm_write(tsens,TSENS_TM_INT_ENABLE,TSENS_TM_INT_ALL);
	return 0;
}

int tsens_cleanup(qcom_tsens*tsens){
	irq_handler handler;
	int r;
	if(!tsens)return EINVAL;
	tsens_tm_write(tsens,TSENS_TM_INT_ENABLE,0);
	if(tsens->thermal.registered&&(r=thermal_device_unregister(&tsens->thermal))!=0){
		tsens_tm_write(tsens,TSENS_TM_INT_ENABLE,TSENS_TM_INT_ALL);
		return r;
	}
	for(unsigned i=0;i<ARRAY_SIZE(tsens->irq_registered);i++){
		if(!tsens->irq_registered[i])continue;
		handler=tsens->variant->combined?tsens_combined_irq:
			(i?tsens_critical_irq:tsens_uplow_irq);
		if((r=irq_unregister_handler(tsens->irq[i],handler,tsens))!=0&&r!=ENOENT)
			return r;
		tsens->irq_registered[i]=false;
	}
	if(tsens->variant->no_rpm){
		uint32_t ctrl=tsens_srot_read(tsens,TSENS_SROT_CTRL);
		tsens_srot_write(tsens,TSENS_SROT_CTRL,(ctrl&~TSENS_SROT_CTRL_ENABLE)|TSENS_SROT_CTRL_SW_RESET);
	}
	return 0;
}
