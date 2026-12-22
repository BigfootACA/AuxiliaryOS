// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm TSENS v2 register layout and hardware operations. */

#include"tsens.h"

#define TSENS_SROT_HW_VERSION             0x0000U
#define TSENS_SROT_CTRL                   0x0004U
#define TSENS_SROT_MEASURE_PERIOD         0x0008U
#define TSENS_SROT_CONVERSION(id)         (0x0060U+(id)*4U)
#define TSENS_SROT_CTRL_ENABLE            BIT(0)
#define TSENS_SROT_CTRL_SW_RESET          BIT(1)
#define TSENS_SROT_CTRL_SENSOR_EN_MASK    (0xffffU<<3)
#define TSENS_SROT_CTRL_RESULT_TEMP       BIT(21)
#define TSENS_SROT_CONVERSION_SHIFT       (3U<<23)
#define TSENS_SROT_CONVERSION_SLOPE_MASK  (0x1fffU<<10)
#define TSENS_SROT_CONVERSION_CZERO_MASK  0x03ffU
#define TSENS_SROT_SLOPE_DEFAULT          0x0cd0U
#define TSENS_SROT_CZERO_DEFAULT          0x016aU
#define TSENS_TWO_POINT_SHIFTED_GAIN      921600U
#define TSENS_ONE_POINT_CZERO_CONST       94U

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
#define TSENS_TM_TRDY                     0x00e4U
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

const qcom_tsens_layout tsens_v2_layout={
	.srot_hw_version=TSENS_SROT_HW_VERSION,
	.srot_ctrl=TSENS_SROT_CTRL,
	.srot_measure_period=TSENS_SROT_MEASURE_PERIOD,
	.srot_conversion=TSENS_SROT_CONVERSION(0),
	.tm_int_enable=TSENS_TM_INT_ENABLE,
	.tm_uplow_status=TSENS_TM_UPLOW_STATUS,
	.tm_uplow_clear=TSENS_TM_UPLOW_CLEAR,
	.tm_uplow_mask=TSENS_TM_UPLOW_MASK,
	.tm_critical_status=TSENS_TM_CRITICAL_STATUS,
	.tm_critical_clear=TSENS_TM_CRITICAL_CLEAR,
	.tm_critical_mask=TSENS_TM_CRITICAL_MASK,
	.tm_uplow_threshold=TSENS_TM_UPLOW_THRESHOLD(0),
	.tm_critical_threshold=TSENS_TM_CRITICAL_THRESHOLD(0),
	.tm_sensor_status=TSENS_TM_SENSOR_STATUS(0),
	.tm_trdy=TSENS_TM_TRDY,
	.tm_watchdog_log=TSENS_TM_WDOG_LOG,
	.threshold_stride=4,
	.sensor_stride=4,
	.temp_shift=0,
	.valid_shift=21,
	.trdy_shift=0,
	.sensor_enable_shift=3,
	.temp_mask=TSENS_TM_TEMP_MASK,
	.sensor_enable_mask=0xffffU,
	.temp_signed=true,
};

const qcom_tsens_variant tsens_v2_generic={
	.ops=&tsens_v2_ops,
	.layout=&tsens_v2_layout,
	.trip_min=TSENS_TRIP_MIN_GENERIC,
	.trip_max=TSENS_TRIP_MAX_GENERIC,
};
const qcom_tsens_variant tsens_v2_ipq8074={
	.ops=&tsens_v2_ops,
	.layout=&tsens_v2_layout,
	.trip_min=TSENS_TRIP_MIN_IPQ,
	.trip_max=TSENS_TRIP_MAX_IPQ,
	.combined=true,
};
const qcom_tsens_variant tsens_v2_ipq5332={
	.ops=&tsens_v2_no_rpm_ops,
	.layout=&tsens_v2_layout,
	.hw_mask=0xf800U,
	.sensor_base=11,
	.sensors=5,
	.trip_min=TSENS_TRIP_MIN_IPQ,
	.trip_max=TSENS_TRIP_MAX_IPQ,
	.combined=true,
	.no_rpm=true,
};
const qcom_tsens_variant tsens_v2_ipq5424={
	.ops=&tsens_v2_no_rpm_ops,
	.layout=&tsens_v2_layout,
	.hw_mask=0xfe00U,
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

static int tsens_v2_get_temp(qcom_tsens*tsens,unsigned sensor,int*millidegrees){
	const qcom_tsens_layout*layout=tsens->variant->layout;
	uint32_t value=0;
	int32_t signed_value;
	if(unlikely(!millidegrees||sensor>=TSENS_MAX_SENSORS))return EINVAL;
	for(unsigned retry=0;retry<200U;retry++){
		value=tsens_tm_read(tsens,TSENS_TM_SENSOR_STATUS(sensor));
		if(value&BIT(layout->valid_shift))break;
		usleep(100);
	}
	if(!(value&BIT(layout->valid_shift)))return ETIMEDOUT;
	value=(value>>layout->temp_shift)&layout->temp_mask;
	if(layout->temp_signed&&(value&BIT(11)))
		signed_value=(int32_t)(value|~layout->temp_mask);
	else signed_value=(int32_t)value;
	*millidegrees=signed_value*100;
	return 0;
}

static int tsens_v2_set_high_trip(qcom_tsens*tsens,unsigned sensor,int millidegrees){
	uint32_t value,bit;
	uintn_t flags;
	int decicelsius;
	if(unlikely(sensor>=TSENS_MAX_SENSORS))return EINVAL;
	if(millidegrees<tsens->variant->trip_min||millidegrees>tsens->variant->trip_max)return ERANGE;
	decicelsius=millidegrees/100;
	bit=(uint32_t)BIT(sensor);
	flags=spinlock_lock_irqsave(&tsens->lock);
	value=tsens_tm_read(tsens,TSENS_TM_UPLOW_THRESHOLD(sensor));
	value=(value&TSENS_TM_TEMP_MASK)|
		(((uint32_t)decicelsius&TSENS_TM_TEMP_MASK)<<12);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_THRESHOLD(sensor),value);
	value=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK)&~TSENS_TM_UP_MASK(bit);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,value);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	return 0;
}

static void tsens_clear_uplow(qcom_tsens*tsens,uint32_t bits);

static int tsens_v2_set_trips(qcom_tsens*tsens,unsigned sensor,int low,int high){
	const qcom_tsens_layout*layout=tsens->variant->layout;
	unsigned threshold=layout->tm_uplow_threshold+
		sensor*layout->threshold_stride;
	uint32_t value,mask,bit=(uint32_t)BIT(sensor);
	uintn_t flags;
	bool arm_low,arm_high;
	if(unlikely(sensor>=TSENS_MAX_SENSORS))return EINVAL;
	arm_low=low>=tsens->variant->trip_min&&low<=tsens->variant->trip_max;
	arm_high=high>=tsens->variant->trip_min&&high<=tsens->variant->trip_max;
	flags=spinlock_lock_irqsave(&tsens->lock);
	value=tsens_tm_read(tsens,threshold);
	mask=tsens_tm_read(tsens,layout->tm_uplow_mask)|
		(bit&0xffffU)|((bit&0xffffU)<<16);
	tsens_tm_write(tsens,layout->tm_uplow_mask,mask);
	tsens_clear_uplow(tsens,(bit&0xffffU)|((bit&0xffffU)<<16));
	if(arm_low){
		int decicelsius=low/100-(low%100<0);
		value=(value&~0x0fffU)|((uint32_t)decicelsius&0x0fffU);
		mask&=~(bit&0xffffU);
	}
	if(arm_high){
		int decicelsius=high/100+(high%100>0);
		value=(value&~(0x0fffU<<12))|
			(((uint32_t)decicelsius&0x0fffU)<<12);
		mask&=~((bit&0xffffU)<<16);
	}
	tsens_tm_write(tsens,threshold,value);
	tsens_tm_write(tsens,layout->tm_uplow_mask,mask);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	return (low!=INT_MIN&&!arm_low)||(high!=INT_MAX&&!arm_high)?EOPNOTSUPP:0;
}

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
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask|pending);
	tsens_clear_uplow(tsens,pending);
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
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
		for(unsigned i=0;i<tsens->sensor_count;i++){
			unsigned id=tsens->sensor_ids[i];
			if(pending&BIT(id))
				dev_err(tsens->dev,"sensor %u critical temperature interrupt",id);
		}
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

static int tsens_v2_calibrate(qcom_tsens*tsens){
	uint32_t mode,base0,base1,offset,slope,czero,value;
	char name[32];
	int r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"mode",&mode))!=0)return r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"base0",&base0))!=0)return r;
	if((r=nvmem_cell_read_variable_le_u32(tsens->dev,"base1",&base1))!=0)return r;
	if(mode==TSENS_CALIB_TWO_POINT&&base1<=base0)return ERANGE;
	for(unsigned i=0;i<tsens->sensor_count;i++){
		unsigned id=tsens->sensor_ids[i];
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

static int tsens_v2_initialize_no_rpm(qcom_tsens*tsens){
	const qcom_tsens_layout*layout=tsens->variant->layout;
	uint32_t ctrl;
	int r;
	if((r=tsens_check_resource(tsens->srot_size,TSENS_SROT_CONVERSION(tsens->sensor_last),4))!=0)
		return r;
	ctrl=tsens_srot_read(tsens,TSENS_SROT_CTRL);
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl|TSENS_SROT_CTRL_SW_RESET);
	tsens_srot_write(tsens,TSENS_SROT_MEASURE_PERIOD,1);
	ctrl&=~(TSENS_SROT_CTRL_SENSOR_EN_MASK|TSENS_SROT_CTRL_SW_RESET);
	ctrl|=(tsens->sensor_mask&layout->sensor_enable_mask)<<layout->sensor_enable_shift;
	ctrl|=TSENS_SROT_CTRL_RESULT_TEMP;
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl);
	tsens_srot_write(tsens,TSENS_SROT_CTRL,ctrl|TSENS_SROT_CTRL_ENABLE);
	return 0;
}

static int tsens_v2_init(qcom_tsens*tsens){
	uint32_t version,mask;
	int r;
	if((r=tsens_check_resource(tsens->tm_size,TSENS_TM_SENSOR_STATUS(tsens->sensor_last),4))!=0)return r;
	if((r=tsens_check_resource(tsens->srot_size,TSENS_SROT_CTRL,4))!=0)return r;
	version=tsens_srot_read(tsens,TSENS_SROT_HW_VERSION);
	tsens->version_major=(uint8_t)(version>>28);
	tsens->version_minor=(uint16_t)((version>>16)&0x0fffU);
	if(tsens->variant->no_rpm){
		if((r=tsens_v2_initialize_no_rpm(tsens))!=0)return r;
	}else if(!(tsens_srot_read(tsens,TSENS_SROT_CTRL)&TSENS_SROT_CTRL_ENABLE))
		return ENODEV;
	mask=tsens_tm_read(tsens,TSENS_TM_UPLOW_MASK)|
		TSENS_TM_LOW_MASK(tsens->sensor_mask)|TSENS_TM_UP_MASK(tsens->sensor_mask);
	tsens_tm_write(tsens,TSENS_TM_UPLOW_MASK,mask);
	tsens_clear_uplow(tsens,TSENS_TM_LOW_MASK(tsens->sensor_mask)|TSENS_TM_UP_MASK(tsens->sensor_mask));
	mask=tsens_tm_read(tsens,TSENS_TM_CRITICAL_MASK)|tsens->sensor_mask;
	tsens_tm_write(tsens,TSENS_TM_CRITICAL_MASK,mask);
	tsens_clear_critical(tsens,tsens->sensor_mask);
	if(tsens->version_major==2U&&tsens->version_minor>2U&&
	   tsens_check_resource(tsens->tm_size,TSENS_TM_WDOG_LOG,4)==0){
		tsens->watchdog=true;
		mask=tsens_tm_read(tsens,TSENS_TM_CRITICAL_MASK);
		mask=(mask&~TSENS_TM_WDOG_BARK)|TSENS_TM_CC_MON;
		tsens_tm_write(tsens,TSENS_TM_CRITICAL_MASK,mask);
	}
	tsens_tm_write(tsens,TSENS_TM_INT_ENABLE,TSENS_TM_INT_ALL);
	return 0;
}

static void tsens_v2_disable(qcom_tsens*tsens){
	uint32_t ctrl;
	tsens_tm_write(tsens,TSENS_TM_INT_ENABLE,0);
	if(!tsens->variant->no_rpm)return;
	ctrl=tsens_srot_read(tsens,TSENS_SROT_CTRL);
	tsens_srot_write(tsens,TSENS_SROT_CTRL,(ctrl&~TSENS_SROT_CTRL_ENABLE)|TSENS_SROT_CTRL_SW_RESET);
}

const qcom_tsens_ops tsens_v2_ops={
	.init=tsens_v2_init,
	.get_temp=tsens_v2_get_temp,
	.set_high_trip=tsens_v2_set_high_trip,
	.set_trips=tsens_v2_set_trips,
	.uplow_irq=tsens_handle_uplow,
	.critical_irq=tsens_handle_critical,
	.disable=tsens_v2_disable,
};

const qcom_tsens_ops tsens_v2_no_rpm_ops={
	.init=tsens_v2_init,
	.calibrate=tsens_v2_calibrate,
	.get_temp=tsens_v2_get_temp,
	.set_high_trip=tsens_v2_set_high_trip,
	.set_trips=tsens_v2_set_trips,
	.uplow_irq=tsens_handle_uplow,
	.critical_irq=tsens_handle_critical,
	.disable=tsens_v2_disable,
};
