/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm QPNP PMIC temperature alarm core, based on Linux mainline. */

#define TAG "qcom-spmi-temp-alarm"
#include"qcom-spmi-temp-alarm.h"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/core/irq.h>

#define QPNP_TM_REG_DIG_MINOR         0x00U
#define QPNP_TM_REG_DIG_MAJOR         0x01U
#define QPNP_TM_REG_TYPE              0x04U
#define QPNP_TM_REG_SUBTYPE           0x05U
#define QPNP_TM_REG_STATUS            0x08U
#define QPNP_TM_REG_IRQ_STATUS        0x10U
#define QPNP_TM_TYPE                  0x09U
#define QPNP_TM_SUBTYPE_GEN1          0x08U
#define QPNP_TM_SUBTYPE_GEN2          0x09U
#define QPNP_TM_SUBTYPE_LITE          0xc0U
#define QPNP_TM_STATUS_GEN1_STAGE     0x03U
#define QPNP_TM_STATUS_GEN2_STATE     0x70U
#define QPNP_TM_STATUS_GEN2_SHIFT     4U
#define QPNP_TM_IRQ_STATUS            BIT(0)
#define QPNP_TM_STAGE_HYSTERESIS      2000
#define QPNP_TM_DEFAULT_TEMP          37000

static const uint8_t qpnp_tm_alarm_state_map[8]={0,1,1,2,2,3,3,3};

int qpnp_tm_read(qpnp_tm_chip*chip,unsigned offset,uint8_t*value){
	if(unlikely(!chip||!value||(uint32_t)chip->base+offset>UINT16_MAX))return ERANGE;
	return spmi_read(&chip->spmi,(uint16_t)(chip->base+offset),value,1);
}

int qpnp_tm_write(qpnp_tm_chip*chip,unsigned offset,uint8_t value){
	if(unlikely(!chip||(uint32_t)chip->base+offset>UINT16_MAX))return ERANGE;
	return spmi_write(&chip->spmi,(uint16_t)(chip->base+offset),&value,1);
}

static int qpnp_tm_get_stage_locked(qpnp_tm_chip*chip,unsigned*stage){
	uint8_t value;
	uint8_t state;
	int r;
	if(chip->kind==QPNP_TM_LITE){
		if((r=qpnp_tm_read(chip,QPNP_TM_REG_IRQ_STATUS,&value))!=0)return r;
		*stage=(value&QPNP_TM_IRQ_STATUS)?1U:0U;
		return 0;
	}
	if((r=qpnp_tm_read(chip,QPNP_TM_REG_STATUS,&value))!=0)return r;
	if(chip->subtype==QPNP_TM_SUBTYPE_GEN1)*stage=value&QPNP_TM_STATUS_GEN1_STAGE;
	else{
		state=(value&QPNP_TM_STATUS_GEN2_STATE)>>QPNP_TM_STATUS_GEN2_SHIFT;
		*stage=qpnp_tm_alarm_state_map[state];
	}
	return 0;
}

static int qpnp_tm_decode_temp(qpnp_tm_chip*chip,unsigned stage){
	if(!stage||stage>QPNP_TM_STAGE_COUNT)return 0;
	return chip->thresholds[stage-1U];
}

static int qpnp_tm_update_no_adc_locked(qpnp_tm_chip*chip){
	unsigned old_stage;
	unsigned new_stage;
	int r;
	if((r=qpnp_tm_get_stage_locked(chip,&new_stage))!=0)return r;
	old_stage=chip->stage;
	if(new_stage>old_stage)
		chip->temperature=qpnp_tm_decode_temp(chip,new_stage)+QPNP_TM_STAGE_HYSTERESIS;
	else if(new_stage<old_stage)
		chip->temperature=qpnp_tm_decode_temp(chip,new_stage+1U)-QPNP_TM_STAGE_HYSTERESIS;
	chip->stage=new_stage;
	return 0;
}

int qpnp_tm_threshold_init(qpnp_tm_chip*chip){
	uintn_t flags;
	unsigned stage;
	int r;
	flags=spinlock_lock_irqsave(&chip->lock);
	r=qpnp_tm_sync_thresholds(chip);
	if(!r)r=qpnp_tm_get_stage_locked(chip,&stage);
	if(!r){
		chip->stage=stage;
		chip->temperature=QPNP_TM_DEFAULT_TEMP;
		if(stage)chip->temperature=qpnp_tm_decode_temp(chip,stage);
	}
	spinlock_unlock_irqrestore(&chip->lock,flags);
	return r;
}

int qpnp_tm_get_temp(thermal_device*thermal,unsigned channel,int*temperature){
	qpnp_tm_chip*chip=thermal?thermal->private:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!chip||!temperature||channel!=0))return EINVAL;
	if(!chip->initialized){
		*temperature=QPNP_TM_DEFAULT_TEMP;
		return 0;
	}
	if(chip->adc){
		int value;
		if((r=sensor_channel_read_scaled(chip->adc,-3,&value))!=0)return r;
		chip->temperature=value;
		*temperature=value;
		return 0;
	}
	flags=spinlock_lock_irqsave(&chip->lock);
	r=qpnp_tm_update_no_adc_locked(chip);
	if(!r)*temperature=chip->temperature;
	spinlock_unlock_irqrestore(&chip->lock,flags);
	return r;
}

bool qpnp_tm_irq(unsigned irq,void*arg){
	qpnp_tm_chip*chip=arg;
	uintn_t flags;
	(void)irq;
	if(!chip)return false;
	if(!chip->adc){
		flags=spinlock_lock_irqsave(&chip->lock);
		(void)qpnp_tm_update_no_adc_locked(chip);
		spinlock_unlock_irqrestore(&chip->lock,flags);
	}
	// the stage 2 hardware shutdown may be overridden: the thermal core has to act
	thermal_device_update(&chip->thermal);
	return true;
}

int qpnp_tm_cleanup(qpnp_tm_chip*chip){
	int r=0,step;
	if(!chip)return EINVAL;
	if(chip->thermal.registered){
		if((step=thermal_device_unregister(&chip->thermal))!=0&&!r)r=step;
	}
	if(chip->irq_registered){
		step=irq_unregister_handler(chip->irq,qpnp_tm_irq,chip);
		if(step&&step!=ENOENT&&!r)r=step;
		chip->irq_registered=false;
	}
	chip->initialized=false;
	if(chip->adc)sensor_channel_put(chip->adc);
	chip->adc=NULL;
	return r;
}

static int qpnp_tm_identity_absent(qpnp_tm_chip*chip,unsigned offset,int error){
	chip->absent_reports++;
	dev_debug(chip->dev,"SPMI peripheral absent at SID %u address %#x",
		chip->spmi.sid,(unsigned)(chip->base+offset));
	return error==EIO||error==ENXIO?ENODEV:error;
}

int qpnp_tm_identify(qpnp_tm_chip*chip){
	uint16_t revision;
	uint8_t type;
	int r;
	if((r=qpnp_tm_read(chip,QPNP_TM_REG_TYPE,&type))!=0)
		return qpnp_tm_identity_absent(chip,QPNP_TM_REG_TYPE,r);
	if((r=qpnp_tm_read(chip,QPNP_TM_REG_SUBTYPE,&chip->subtype))!=0)
		return qpnp_tm_identity_absent(chip,QPNP_TM_REG_SUBTYPE,r);
	if(
		(r=qpnp_tm_read(chip,QPNP_TM_REG_DIG_MAJOR,&chip->dig_major))!=0||
		(r=qpnp_tm_read(chip,QPNP_TM_REG_DIG_MINOR,&chip->dig_minor))!=0
	){
		dev_warn(chip->dev,"temperature alarm probe read failed: %s",strerror(r));
		return r;
	}
	if(
		type!=QPNP_TM_TYPE||
		(chip->subtype!=QPNP_TM_SUBTYPE_GEN1&&chip->subtype!=QPNP_TM_SUBTYPE_GEN2&&chip->subtype!=QPNP_TM_SUBTYPE_LITE)
	){
		dev_debug(chip->dev,"temperature alarm absent: type %#x subtype %#x revision %u.%u",
			type,chip->subtype,chip->dig_major,chip->dig_minor);
		return ENODEV;
	}
	if(chip->subtype==QPNP_TM_SUBTYPE_GEN1)chip->kind=QPNP_TM_GEN1;
	else if(chip->subtype==QPNP_TM_SUBTYPE_LITE)chip->kind=QPNP_TM_LITE;
	else if(chip->dig_major==0)chip->kind=QPNP_TM_GEN2_V0;
	else if(chip->dig_major==1)chip->kind=QPNP_TM_GEN2_V1;
	else chip->kind=QPNP_TM_GEN2_V2;
	revision=(uint16_t)chip->dig_major<<8|chip->dig_minor;
	if(
		chip->subtype==QPNP_TM_SUBTYPE_GEN2&&
		(revision==0x0001||revision==0x0002||revision==0x0100||revision==0x0101)
	)chip->require_stage2_shutdown=true;
	return 0;
}
