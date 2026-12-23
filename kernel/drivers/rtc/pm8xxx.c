/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PM8xxx RTC, based on Linux drivers/rtc/rtc-pm8xxx.c. */

#define TAG "pm8xxx-rtc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<efi/efi_spec.h>
#include<kernel/firmware/efi-call.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/reboot.h>
#include<kernel/time/rtc.h>
#include<kernel/power/suspend.h>
#include<kernel/soc/spmi.h>
#include<kernel/storage/eeprom.h>
#include<kernel/firmware/efi-rt.h>

#define PM8XXX_RTC_ENABLE       BIT(7)
#define PM8XXX_ALARM_CLEAR      BIT(0)
#define PM8XXX_RTC_BYTES        4U
#define RTC_TIMESTAMP_EPOCH_GPS 315964800U
#define QPNP_PERPH_SUBTYPE       0x05U
#define QPNP_RTC_SUBTYPE         0x01U
#define QPNP_ALARM_SUBTYPE       0x03U
#define QPNP_RTC_CTRL            0x46U
#define QPNP_RTC_WRITE           0x40U
#define QPNP_RTC_READ            0x48U
#define QPNP_ALARM_RW            0x40U
#define QPNP_ALARM_CTRL          0x46U
#define QPNP_ALARM_CTRL2         0x48U
#define QPNP_ALARM_ABORT         BIT(0)

typedef struct pm8xxx_rtc_regs{
	uint16_t ctrl;
	uint16_t write;
	uint16_t read;
	uint16_t alarm_ctrl;
	uint16_t alarm_ctrl2;
	uint16_t alarm_rw;
	uint8_t alarm_en;
}pm8xxx_rtc_regs;

typedef struct qcom_uefi_rtc_info{
	uint32_t offset_gps;
	uint8_t reserved[8];
}cdecl_attr_packed qcom_uefi_rtc_info;
static_assert(
	sizeof(qcom_uefi_rtc_info)==12,
	"Qualcomm UEFI RTC info size mismatch"
);

typedef struct pm8xxx_rtc{
	device*dev;
	spmi_device spmi;
	spmi_device alarm_spmi;
	const pm8xxx_rtc_regs*regs;
	pm8xxx_rtc_regs downstream_regs;
	nvmem_cell*offset_cell;
	qcom_uefi_rtc_info rtc_info;
	uint32_t offset;
	uint32_t reference;
	bool calibrated;
	unsigned alarm_irq;
	wake_source*wake;
	mutex op_lock;
	spinlock hw_lock;
	bool allow_set_time;
	bool use_uefi;
	bool has_alarm;
	bool alarm_split;
	bool irq_registered;
	bool notifier_registered;
	bool offset_dirty;
}pm8xxx_rtc;

static const pm8xxx_rtc_regs pm8921_regs={
	.ctrl=0x011d,
	.write=0x011f,
	.read=0x0123,
	.alarm_rw=0x0127,
	.alarm_ctrl=0x011d,
	.alarm_ctrl2=0x011e,
	.alarm_en=BIT(1),
};

static const pm8xxx_rtc_regs pm8058_regs={
	.ctrl=0x01e8,
	.write=0x01ea,
	.read=0x01ee,
	.alarm_rw=0x01f2,
	.alarm_ctrl=0x01e8,
	.alarm_ctrl2=0x01e9,
	.alarm_en=BIT(1),
};

static const pm8xxx_rtc_regs pm8941_regs={
	.ctrl=0x6046,
	.write=0x6040,
	.read=0x6048,
	.alarm_rw=0x6140,
	.alarm_ctrl=0x6146,
	.alarm_ctrl2=0x6148,
	.alarm_en=BIT(7),
};

static const pm8xxx_rtc_regs pmk8350_regs={
	.ctrl=0x6146,
	.write=0x6140,
	.read=0x6148,
	.alarm_rw=0x6240,
	.alarm_ctrl=0x6246,
	.alarm_ctrl2=0x6248,
	.alarm_en=BIT(7),
};

static const pm8xxx_rtc_regs qpnp_child_regs;

static uint32_t get_le32(const uint8_t*value){
	return (uint32_t)value[0]|(uint32_t)value[1]<<8|
		(uint32_t)value[2]<<16|(uint32_t)value[3]<<24;
}

static void put_le32(uint8_t*value,uint32_t data){
	value[0]=(uint8_t)data,value[1]=(uint8_t)(data>>8);
	value[2]=(uint8_t)(data>>16),value[3]=(uint8_t)(data>>24);
}

/* A secure counter page may still leave its alarm page to this EE. */
static spmi_device*pm8xxx_bus(pm8xxx_rtc*rtc,uint16_t reg){
	if(rtc->alarm_split&&(reg&0xff00U)==(rtc->regs->alarm_rw&0xff00U))
		return &rtc->alarm_spmi;
	return &rtc->spmi;
}

static int pm8xxx_read(pm8xxx_rtc*rtc,uint16_t reg,void*data,size_t len){
	if((uint32_t)reg+len>UINT16_MAX+1U)return ERANGE;
	return spmi_read(pm8xxx_bus(rtc,reg),reg,data,len);
}

static int pm8xxx_write(
	pm8xxx_rtc*rtc,uint16_t reg,const void*data,size_t len
){
	if((uint32_t)reg+len>UINT16_MAX+1U)return ERANGE;
	return spmi_write(pm8xxx_bus(rtc,reg),reg,data,len);
}

static int pm8xxx_update(
	pm8xxx_rtc*rtc,uint16_t reg,uint8_t mask,uint8_t value
){
	return spmi_update_bits(pm8xxx_bus(rtc,reg),reg,mask,value);
}

/* An observed counter has no UTC offset until something calibrates it. */
static bool pm8xxx_offset_known(pm8xxx_rtc*rtc){
	return !rtc->spmi.observer||rtc->offset_cell||rtc->use_uefi||rtc->calibrated;
}

static int pm8xxx_enable_counter(pm8xxx_rtc *rtc)
{
	uint8_t control;
	int r;

	r = pm8xxx_read(rtc, rtc->regs->ctrl, &control, 1);
	if (r || (control & PM8XXX_RTC_ENABLE))
		return r;
	return pm8xxx_update(rtc,rtc->regs->ctrl,PM8XXX_RTC_ENABLE,PM8XXX_RTC_ENABLE);
}

static int pm8xxx_read_raw_locked(pm8xxx_rtc*rtc,uint32_t*seconds){
	uint8_t value[PM8XXX_RTC_BYTES],lsb;
	int r;
	if((r=pm8xxx_read(rtc,rtc->regs->read,value,sizeof(value)))!=0||(r=pm8xxx_read(rtc,rtc->regs->read,&lsb,1))!=0)return r;
	/* Re-sample all bytes if the low byte carried during the first read. */
	if(lsb<value[0]&&(r=pm8xxx_read(rtc,rtc->regs->read,value,sizeof(value)))!=0)
		return r;
	*seconds=get_le32(value);
	return 0;
}

static int pm8xxx_read_raw(pm8xxx_rtc*rtc,uint32_t*seconds){
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_read_raw_locked(rtc,seconds);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	return r;
}

static int pm8xxx_set_hw_time(pm8xxx_rtc*rtc,uint32_t seconds){
	uint8_t value[PM8XXX_RTC_BYTES],alarm_ctrl;
	uintn_t flags;
	bool alarm_enabled=false;
	int r,restore_r;
	put_le32(value,seconds);
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_read(rtc,rtc->regs->alarm_ctrl,&alarm_ctrl,1);
	if(!r){
		alarm_enabled=(alarm_ctrl&rtc->regs->alarm_en)!=0;
		r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,0);
	}
	if(!r)r=pm8xxx_update(rtc,rtc->regs->ctrl,PM8XXX_RTC_ENABLE,0);
	if(!r)r=pm8xxx_write(rtc,rtc->regs->write,(uint8_t[]){0},1);
	if(!r)r=pm8xxx_write(rtc,(uint16_t)(rtc->regs->write+1),&value[1],sizeof(value)-1);
	if(!r)r=pm8xxx_write(rtc,rtc->regs->write,value,1);
	restore_r=pm8xxx_update(rtc,rtc->regs->ctrl,PM8XXX_RTC_ENABLE,PM8XXX_RTC_ENABLE);
	if(!r)r=restore_r;
	if(alarm_enabled){
		restore_r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,rtc->regs->alarm_en);
		if(!r)r=restore_r;
	}
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	return r;
}

static int pm8xxx_efi_errno(efi_status status){
	switch(status){
		case efi_success:return 0;
		case efi_invalid_parameter:return EINVAL;
		case efi_unsupported:return ENOTSUP;
		case efi_buffer_too_small:return ENOSPC;
		case efi_not_ready:return EAGAIN;
		case efi_write_protected:return EROFS;
		case efi_out_of_resources:return ENOMEM;
		case efi_not_found:return ENOENT;
		case efi_access_denied:return EACCES;
		case efi_timeout:return ETIMEDOUT;
		default:return EIO;
	}
}

static const efi_guid qcom_uefi_rtc_guid={
	.data1=0x882f8c2b,
	.data2=0x9646,
	.data3=0x435f,
	.data4={0x8d,0xe5,0xf2,0x08,0xff,0x80,0xc1,0xbd},
};
static const char16 qcom_uefi_rtc_name[]=L"RTCInfo";

static int pm8xxx_read_uefi_offset(pm8xxx_rtc*rtc){
	uintn_t size=sizeof(rtc->rtc_info);
	efi_status status;
	if(!efi_rt.rt||!efi_rt.rt->get_var)return ENODEV;
	status=efi_firmware_variable_get(qcom_uefi_rtc_name,&qcom_uefi_rtc_guid,NULL,&size,&rtc->rtc_info);
	if(status!=efi_success)return pm8xxx_efi_errno(status);
	if(size!=sizeof(rtc->rtc_info))return EINVAL;
	rtc->offset=rtc->rtc_info.offset_gps+RTC_TIMESTAMP_EPOCH_GPS;
	return 0;
}

static int pm8xxx_write_uefi_offset(pm8xxx_rtc*rtc,uint32_t offset){
	uint32_t attributes=EFI_VARIABLE_NON_VOLATILE|
		EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	efi_status status;
	if(!efi_rt.rt||!efi_rt.rt->set_var)return ENODEV;
	rtc->rtc_info.offset_gps=offset-RTC_TIMESTAMP_EPOCH_GPS;
	status=efi_firmware_variable_set(qcom_uefi_rtc_name,&qcom_uefi_rtc_guid,attributes,sizeof(rtc->rtc_info),&rtc->rtc_info);
	return pm8xxx_efi_errno(status);
}

static int pm8xxx_read_nvmem_offset(pm8xxx_rtc*rtc){
	uint8_t value[sizeof(uint32_t)];
	int r;
	if(nvmem_cell_size(rtc->offset_cell)!=sizeof(value))return EINVAL;
	if((r=nvmem_cell_read_buf(rtc->offset_cell,value,sizeof(value)))!=0)
		return r;
	rtc->offset=get_le32(value);
	return 0;
}

static int pm8xxx_write_nvmem_offset(pm8xxx_rtc*rtc,uint32_t offset){
	uint8_t value[sizeof(uint32_t)];
	put_le32(value,offset);
	return nvmem_cell_write(rtc->offset_cell,value,sizeof(value));
}

static int pm8xxx_probe_offset(pm8xxx_rtc*rtc){
	fdt tree=device_get_fdt(rtc->dev);
	int len,r;
	rtc->offset_cell=nvmem_cell_get(rtc->dev,"offset");
	if(rtc->offset_cell)return pm8xxx_read_nvmem_offset(rtc);
	r=errno;
	if(r!=ENOENT)return r?:ENODEV;
	rtc->use_uefi=tree&&fdt_getprop(tree,rtc->dev->of.node,"qcom,uefi-rtc-info",&len)!=NULL;
	if(!rtc->use_uefi)return 0;
	if(!efi_rt.rt){
		dev_notice(rtc->dev,"waiting for UEFI RTC offset services");
		return EPROBE_DEFER;
	}
	return pm8xxx_read_uefi_offset(rtc);
}

static int pm8xxx_store_offset(pm8xxx_rtc*rtc,uint32_t offset){
	if(rtc->offset_cell)return pm8xxx_write_nvmem_offset(rtc,offset);
	if(rtc->use_uefi)return pm8xxx_write_uefi_offset(rtc,offset);
	return ENODEV;
}

static uint32_t pm8xxx_abs_diff(uint32_t first,uint32_t second){
	return first>second?first-second:second-first;
}

static int pm8xxx_flush_offset(pm8xxx_rtc*rtc){
	int r;
	if(!rtc->offset_dirty)return 0;
	if((r=pm8xxx_store_offset(rtc,rtc->offset))!=0)return r;
	rtc->offset_dirty=false;
	return 0;
}

void pm8xxx_rtc_reboot_notify(kern_reboot_notify_data*data){
	pm8xxx_rtc*rtc=data?data->data:NULL;
	int r;
	if(unlikely(!rtc))return;
	if((r=mutex_lock(&rtc->op_lock))!=0)return;
	r=pm8xxx_flush_offset(rtc);
	mutex_unlock(&rtc->op_lock);
	if(r)dev_warn(rtc->dev,"failed to store the RTC offset: %s",strerror(r));
}

static int pm8xxx_rtc_read_time(device*dev,timespec*time){
	pm8xxx_rtc*rtc;
	uint32_t raw;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!time))return EINVAL;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	r=pm8xxx_read_raw(rtc,&raw);
	if(!r&&rtc->spmi.observer&&!rtc->offset_cell&&!rtc->use_uefi){
		if(!rtc->calibrated)r=ENODATA;
		else if(raw<rtc->reference||raw>UINT32_MAX-rtc->offset){
			dev_warn(dev,"invalidating RTC reference: %s",
				raw<rtc->reference?"counter rollback":"UTC overflow");
			rtc->calibrated=false;
			r=ENODATA;
		}
	}
	if(!r)time->tv_sec=(time_t)(uint32_t)(raw+rtc->offset),time->tv_nsec=0;
	mutex_unlock(&rtc->op_lock);
	return r;
}

static int pm8xxx_rtc_set_time(device*dev,const timespec*time){
	pm8xxx_rtc*rtc;
	uint32_t raw,seconds,offset;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!time||time->tv_sec<0||(uint64_t)time->tv_sec>UINT32_MAX||time->tv_nsec<0||time->tv_nsec>=1000000000L))return EINVAL;
	seconds=(uint32_t)time->tv_sec;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	if(rtc->allow_set_time)r=pm8xxx_set_hw_time(rtc,seconds);
	else if(!rtc->offset_cell&&!rtc->use_uefi){
		/* A read-only PMIC can retain a calibration in RAM for this boot.
		 * Its uptime alone is not a UTC timestamp. */
		if(!rtc->spmi.observer)r=ENODEV;
		else if((r=pm8xxx_read_raw(rtc,&raw))==0){
			if(seconds<raw)r=ERANGE;
			else{
				rtc->reference=raw;
				rtc->offset=seconds-raw;
				rtc->calibrated=true;
			}
		}
	}
	else if((r=pm8xxx_read_raw(rtc,&raw))==0){
		offset=seconds-raw;
		if(offset!=rtc->offset){
			if(pm8xxx_abs_diff(offset,rtc->offset)<30U){
				rtc->offset=offset;
				rtc->offset_dirty=true;
			}else if((r=pm8xxx_store_offset(rtc,offset))==0){
				rtc->offset=offset;
				rtc->offset_dirty=false;
			}
		}
	}
	mutex_unlock(&rtc->op_lock);
	return r;
}

static int pm8xxx_rtc_read_alarm(device*dev,rtc_alarm*alarm){
	pm8xxx_rtc*rtc;
	uint8_t value[PM8XXX_RTC_BYTES],ctrl;
	uintn_t flags;
	uint32_t seconds;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!alarm))return EINVAL;
	if(!rtc->has_alarm)return ENOTSUP;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	if(!pm8xxx_offset_known(rtc)){
		mutex_unlock(&rtc->op_lock);
		return ENODATA;
	}
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_read(rtc,rtc->regs->alarm_rw,value,sizeof(value));
	if(!r)r=pm8xxx_read(rtc,rtc->regs->alarm_ctrl,&ctrl,1);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	if(!r&&!(ctrl&rtc->regs->alarm_en))r=ENODATA;
	if(!r){
		seconds=get_le32(value)+rtc->offset;
		*alarm=(rtc_alarm){
			.time={
				.tv_sec=(time_t)seconds,
				.tv_nsec=0,
			},
			.enabled=(ctrl&rtc->regs->alarm_en)!=0,
			.pending=false,
		};
	}
	mutex_unlock(&rtc->op_lock);
	return r;
}

static int pm8xxx_rtc_set_alarm(device*dev,const rtc_alarm*alarm){
	pm8xxx_rtc*rtc;
	uint8_t value[PM8XXX_RTC_BYTES];
	uintn_t flags;
	uint32_t seconds;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)||!alarm))return EINVAL;
	if(unlikely(alarm->time.tv_sec<0||(uint64_t)alarm->time.tv_sec>UINT32_MAX||alarm->time.tv_nsec<0||alarm->time.tv_nsec>=1000000000L))return EINVAL;
	if(!rtc->has_alarm)return ENOTSUP;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	if(!pm8xxx_offset_known(rtc)){
		mutex_unlock(&rtc->op_lock);
		return ENODATA;
	}
	seconds=(uint32_t)alarm->time.tv_sec-rtc->offset;
	put_le32(value,seconds);
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,0);
	if(!r)r=pm8xxx_write(rtc,rtc->regs->alarm_rw,value,sizeof(value));
	if(!r&&alarm->enabled)r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,rtc->regs->alarm_en);
	wake_source_arm_irq(rtc->wake,!r&&alarm->enabled);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	mutex_unlock(&rtc->op_lock);
	return r;
}

static int pm8xxx_rtc_alarm_enable(device*dev,bool enable){
	pm8xxx_rtc*rtc;
	uint8_t clear[PM8XXX_RTC_BYTES]={0};
	uintn_t flags;
	int r;
	if(unlikely(!dev||!(rtc=dev->data)))return EINVAL;
	if(!rtc->has_alarm)return ENOTSUP;
	if((r=mutex_lock(&rtc->op_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,enable?rtc->regs->alarm_en:0);
	if(!r&&!enable)
		r=pm8xxx_write(rtc,rtc->regs->alarm_rw,clear,sizeof(clear));
	wake_source_arm_irq(rtc->wake,!r&&enable);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	mutex_unlock(&rtc->op_lock);
	return r;
}

const rtc_ops pm8xxx_ops={
	.read_time=pm8xxx_rtc_read_time,
	.set_time=pm8xxx_rtc_set_time,
	.read_alarm=pm8xxx_rtc_read_alarm,
	.set_alarm=pm8xxx_rtc_set_alarm,
	.alarm_enable=pm8xxx_rtc_alarm_enable,
	.alarm_granularity_sec=1,
	.alarm_range_min_sec=0,
	.alarm_range_max_sec=UINT32_MAX,
};

static bool pm8xxx_alarm_irq(unsigned irq,void*arg){
	pm8xxx_rtc*rtc=arg;
	uint8_t clear=PM8XXX_ALARM_CLEAR;
	rtc_alarm_event event={0};
	wake_source*wake;
	uint64_t ticket=0;
	uintn_t flags;
	int r;
	(void)irq;
	if(!rtc)return false;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,rtc->regs->alarm_en,0);
	if(!r&&rtc->regs==&rtc->downstream_regs)
		r=pm8xxx_write(rtc,rtc->regs->alarm_ctrl2,&clear,1);
	else if(!r)r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl2,PM8XXX_ALARM_CLEAR,0);
	if(!r)rtc_alarm_capture(rtc->dev,&event);
	wake=rtc->wake;
	/* The alarm is one-shot: a signal disarms the source until re-armed. */
	ticket=wake_source_signal_irq(wake);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	if(r)dev_warn(rtc->dev,"failed to clear the alarm: %s",strerror(r));
	else dev_dbg(rtc->dev,"alarm fired, wake event %"FMT_U64,ticket);
	rtc_alarm_notify_wakeup(rtc->dev,&event,wake,ticket);
	return true;
}

#ifdef CONFIG_SELFTEST
bool pm8xxx_test_alarm_irq(device*dev){
	pm8xxx_rtc*rtc=dev?dev->data:NULL;
	if(!rtc)return false;
	return pm8xxx_alarm_irq(0,rtc);
}
#endif

static void pm8xxx_cleanup(pm8xxx_rtc*rtc){
	wake_source*wake;
	uintn_t flags;
	if(!rtc)return;
	wake_source_set_irq(rtc->wake,false);
	if(rtc->dev)(void)rtc_unregister(rtc->dev);
	if(rtc->notifier_registered){
		(void)kern_reboot_notify_unregister(
			REBOOT_PRIO_PRE,pm8xxx_rtc_reboot_notify,rtc
		);
		rtc->notifier_registered=false;
	}
	if(rtc->irq_registered)
		irq_unregister_handler(rtc->alarm_irq,pm8xxx_alarm_irq,rtc);
	rtc->irq_registered=false;
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	wake=rtc->wake;
	rtc->wake=NULL;
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
	if(wake)(void)wake_source_unregister(wake);
	if(rtc->offset_cell)nvmem_cell_put(rtc->offset_cell);
	rtc->offset_cell=NULL;
}

/* As Linux rtc-pm8xxx, a usable alarm always wakes; wakeup-source is not needed.
 * Register it as an s2idle wake IRQ, as pl031 does, once its IRQ is live. */
static void pm8xxx_register_wake(pm8xxx_rtc*rtc){
	wake_source*wake;
	uint8_t ctrl=0;
	uintn_t flags;
	int r;
	if(!rtc->has_alarm||!rtc->irq_registered||!suspend_wake_irq_configured())return;
	if((r=wake_source_register("rtc",&wake))!=0){
		dev_warn(rtc->dev,"failed to register the alarm wake source: %s",strerror(r));
		return;
	}
	flags=spinlock_lock_irqsave(&rtc->hw_lock);
	rtc->wake=wake;
	wake_source_set_irq(wake,true);
	r=pm8xxx_read(rtc,rtc->regs->alarm_ctrl,&ctrl,1);
	wake_source_arm_irq(wake,!r&&(ctrl&rtc->regs->alarm_en));
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
}

static int pm8xxx_request_alarm_irq(pm8xxx_rtc*rtc,of_node*node){
	irq_type type;
	int r;
	if((r=of_irq_get(node,0,&rtc->alarm_irq,&type))!=0)return r;
	if(type==IRQ_TYPE_NONE)type=IRQ_TYPE_EDGE_RISING;
	if((r=irq_set_type(rtc->alarm_irq,type))!=0)return r;
	if((r=irq_register(rtc->alarm_irq,pm8xxx_alarm_irq,rtc,"pm8xxx-rtc-alarm"))!=0)return r;
	rtc->irq_registered=true;
	irq_enable(rtc->alarm_irq);
	return 0;
}

static int pm8xxx_parse_qpnp_binding(pm8xxx_rtc*rtc,of_node*alarm_node){
	fdt tree;
	uint32_t base,write_enable=0;
	uint8_t subtype;
	bool found_rtc=false,found_alarm=false;
	int child,r;
	if(unlikely(!rtc||!rtc->dev||!alarm_node||(tree=device_get_fdt(rtc->dev))==NULL))return EINVAL;
	rtc->downstream_regs=(pm8xxx_rtc_regs){.alarm_en=BIT(7)};
	fdt_for_each_subnode(child,tree,rtc->dev->of.node){
		if(!fdt_is_enabled(tree,child))continue;
		if(fdt_getprop_u32(tree,child,"reg",0,&base)<0||base>UINT16_MAX-QPNP_RTC_READ)return EINVAL;
		if((r=spmi_device_init_at(rtc->dev,&rtc->spmi,(uint16_t)base))!=0)return r;
		if((r=pm8xxx_read(rtc,(uint16_t)(base+QPNP_PERPH_SUBTYPE),&subtype,1))!=0)return r;
		switch(subtype){
			case QPNP_RTC_SUBTYPE:
				if(found_rtc)return EINVAL;
				rtc->downstream_regs.ctrl=(uint16_t)(base+QPNP_RTC_CTRL);
				rtc->downstream_regs.write=(uint16_t)(base+QPNP_RTC_WRITE);
				rtc->downstream_regs.read=(uint16_t)(base+QPNP_RTC_READ);
				found_rtc=true;
				break;
			case QPNP_ALARM_SUBTYPE:
				if(found_alarm)return EINVAL;
				rtc->downstream_regs.alarm_rw=(uint16_t)(base+QPNP_ALARM_RW);
				rtc->downstream_regs.alarm_ctrl=(uint16_t)(base+QPNP_ALARM_CTRL);
				rtc->downstream_regs.alarm_ctrl2=(uint16_t)(base+QPNP_ALARM_CTRL2);
				*alarm_node=(of_node){.fdt=rtc->dev->of.fdt,.node=child};
				found_alarm=true;
				break;
			default:return EINVAL;
		}
	}
	if(!found_rtc||!found_alarm)return ENODEV;
	r=fdt_getprop_u32(tree,rtc->dev->of.node,"qcom,qpnp-rtc-write",0,&write_enable);
	if(r<0&&r!=-FDT_ERR_NOTFOUND)return EINVAL;
	rtc->allow_set_time=write_enable!=0;
	rtc->has_alarm=true;
	rtc->regs=&rtc->downstream_regs;
	return 0;
}

/* Kexec loaders that preserve the running device tree may only be able
 * to supply a command line. Accept two decimal u32 values, no suffix. */
static bool pm8xxx_cmdline_reference(uint32_t*count,uint32_t*utc){
	char buffer[24];
	const char*s=cmdline_get_value(buffer,sizeof(buffer),"pm8xxx.rtc_reference");
	uint32_t values[2]={0};
	if(!s)return false;
	for(unsigned i=0;i<2;i++){
		unsigned digits=0;
		while(*s>='0'&&*s<='9'){
			uint32_t digit=(uint32_t)(*s++-'0');
			if(++digits>10||values[i]>(UINT32_MAX-digit)/10U)return false;
			values[i]=values[i]*10U+digit;
		}
		if(!digits||(i==0?*s++!=',':*s!=0))return false;
	}
	*count=values[0];
	*utc=values[1];
	return true;
}

/* Optional bootloader calibration, two big-endian cells sampled together:
 * raw counter seconds, UTC Unix seconds. Never treat uptime as a date. */
static void pm8xxx_observer_reference(pm8xxx_rtc*rtc,fdt tree,uint32_t raw){
	int len;
	uint32_t count,utc;
	const fdt32_t*pair;
	const char*reason=NULL;
	if(!tree||rtc->offset_cell||rtc->use_uefi)return;
	pair=fdt_getprop(tree,rtc->dev->of.node,"auxos,rtc-reference",&len);
	if(pair){
		if(len!=2*(int)sizeof(*pair)){
			dev_warn(rtc->dev,"rejecting RTC reference: invalid size %d",len);
			return;
		}
		count=fdt32_to_cpu(pair[0]);
		utc=fdt32_to_cpu(pair[1]);
	}else if(!pm8xxx_cmdline_reference(&count,&utc)){
		if(cmdline_lookup("pm8xxx.rtc_reference")>=0)
			dev_warn(rtc->dev,"rejecting RTC reference: malformed test parameter");
		return;
	}
	if(count>raw)reason="counter rollback";
	else if(count>utc)reason="negative offset";
	else if(raw-count>UINT32_MAX-utc)reason="UTC overflow";
	if(reason){
		dev_warn(rtc->dev,"rejecting RTC reference: %s",reason);
		return;
	}
	rtc->reference=count;
	rtc->offset=utc-count;
	rtc->calibrated=true;
}

static int pm8xxx_probe(device*dev){
	pm8xxx_rtc*rtc;
	fdt tree;
	of_node alarm_node={0};
	uint8_t control;
	bool qpnp_binding;
	int len,r,register_r;
	if(unlikely(!dev||!(rtc=dev->data)||!dev->of.match||!(rtc->regs=dev->of.match->data)))return EINVAL;
	qpnp_binding=rtc->regs==&qpnp_child_regs;
	rtc->dev=dev;
	spinlock_init(&rtc->hw_lock);
	mutex_init(&rtc->op_lock,"pm8xxx-rtc");
	tree=device_get_fdt(dev);
	if(qpnp_binding){
		if((r=pm8xxx_parse_qpnp_binding(rtc,&alarm_node))!=0)return r;
	}else{
		r=spmi_device_init(dev,&rtc->spmi);
		if(r==ENODEV&&rtc->regs==&pmk8350_regs)
			r=spmi_device_observe(dev,&rtc->spmi);
		if(r)return r;
		rtc->allow_set_time=tree&&fdt_getprop(tree,dev->of.node,"allow-set-time",&len)!=NULL;
		rtc->has_alarm=!(tree&&fdt_getprop(tree,dev->of.node,"qcom,no-alarm",&len)!=NULL);
	}
	if(rtc->spmi.observer){
		rtc->allow_set_time=false;
		/* Only the alarm page is written, and only if this EE owns it. */
		if(rtc->has_alarm&&spmi_device_init_at(
			dev,&rtc->alarm_spmi,(uint16_t)(rtc->regs->alarm_rw&0xff00U)
		)==0)rtc->alarm_split=true;
		else rtc->has_alarm=false;
	}
	if(!rtc->allow_set_time&&(r=pm8xxx_probe_offset(rtc))!=0)goto fail;
	if(!rtc->allow_set_time&&(rtc->offset_cell||rtc->use_uefi)){
		if((r=kern_reboot_notify_register(
			REBOOT_PRIO_PRE,pm8xxx_rtc_reboot_notify,rtc
		))!=0)goto fail;
		rtc->notifier_registered=true;
	}
	if(qpnp_binding){
		if((r=pm8xxx_read(rtc,rtc->regs->ctrl,&control,1))!=0)goto fail;
		if(!(control&PM8XXX_RTC_ENABLE)){
			r=ENODEV;
			goto fail;
		}
		if((r=pm8xxx_update(rtc,rtc->regs->alarm_ctrl,QPNP_ALARM_ABORT,QPNP_ALARM_ABORT))!=0)goto fail;
	}else if(rtc->spmi.observer){
		uint32_t raw;
		if((r=pm8xxx_read(rtc,rtc->regs->ctrl,&control,1))!=0)goto fail;
		if(!(control&PM8XXX_RTC_ENABLE)){r=ENODEV;goto fail;}
		if((r=pm8xxx_read_raw(rtc,&raw))!=0)goto fail;
		pm8xxx_observer_reference(rtc,tree,raw);
		dev_info(dev,"PM8xxx RTC observer, counter %u",raw);
	}else{
		r = pm8xxx_enable_counter(rtc);
		if (r)
			goto fail;
	}
	if(rtc->has_alarm&&(r=pm8xxx_request_alarm_irq(
		rtc,qpnp_binding?&alarm_node:&dev->of
	))!=0){
		if(!rtc->alarm_split)goto fail;
		/* The counter stays usable when its alarm IRQ is not ours. */
		dev_notice(dev,"alarm IRQ unavailable: %s",strerror(r));
		rtc->has_alarm=false;
		rtc->alarm_split=false;
	}
	dev_debug(dev,"RTC offset %u from %s",rtc->offset,
		rtc->allow_set_time?"the writable counter":rtc->offset_cell?"NVMEM":
		rtc->use_uefi?"UEFI RTCInfo":rtc->calibrated?"a boot reference":"nowhere");
	rtc_ops ops=pm8xxx_ops;
	ops.require_live_time=rtc->spmi.observer&&!rtc->offset_cell&&!rtc->use_uefi;
	if(!rtc->has_alarm){
		ops.read_alarm=NULL;
		ops.set_alarm=NULL;
		ops.alarm_enable=NULL;
	}
	register_r=rtc_register_ops(dev,&ops);
	if(register_r&&register_r!=EEXIST){
		r=register_r;
		goto fail;
	}
	if(!register_r)pm8xxx_register_wake(rtc);
	dev_info(dev,"Qualcomm PM8xxx RTC%s%s%s",rtc->has_alarm?" with alarm":" without alarm",
		rtc->wake?", wake source":"",register_r==EEXIST?" (secondary)":"");
	return 0;
fail:
	pm8xxx_cleanup(rtc);
	return r;
}

static int pm8xxx_remove(device*dev){
	pm8xxx_rtc*rtc;
	if(unlikely(!dev||!(rtc=dev->data)))return EINVAL;
	/* Only the shutdown path persists a deferred offset. */
	pm8xxx_cleanup(rtc);
	return 0;
}

static of_match pm8xxx_matches[]={
	{"qcom,pm8018-rtc",&pm8921_regs},
	{"qcom,pm8058-rtc",&pm8058_regs},
	{"qcom,pm8921-rtc",&pm8921_regs},
	{"qcom,pm8941-rtc",&pm8941_regs},
	{"qcom,pmk8350-rtc",&pmk8350_regs},
	{"qcom,qpnp-rtc",&qpnp_child_regs},
	{NULL,NULL},
};

static driver pm8xxx_driver={
	.id="qcom-pm8xxx-rtc",
	.name="Qualcomm PM8xxx RTC",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(pm8xxx_rtc),
	.probe=pm8xxx_probe,
	.remove=pm8xxx_remove,
	.of=pm8xxx_matches,
	.features={.irq=true},
};
REGISTER_DRIVER(pm8xxx_driver);
