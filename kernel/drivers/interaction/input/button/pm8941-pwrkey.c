/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm PM8941/PMK8350 PON keys, based on Linux pm8941-pwrkey.c.
 */

#define TAG "pm8941-pwrkey"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/reboot.h>
#include<kernel/core/panic.h>
#include<kernel/soc/spmi.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/input/input.h>

#define PON_REV2                         0x01U
#define PON_SUBTYPE                      0x05U
#define PON_SUBTYPE_GEN2_PRIMARY         0x04U

#define PON_RT_STS                       0x10U
#define PON_KPDPWR_N_SET                 BIT(0)
#define PON_RESIN_N_SET                  BIT(1)
#define PON_GEN3_RESIN_N_SET             BIT(6)
#define PON_GEN3_KPDPWR_N_SET            BIT(7)

#define PON_PS_HOLD_RST_CTL              0x5aU
#define PON_PS_HOLD_RST_CTL2             0x5bU
#define PON_PS_HOLD_ENABLE               BIT(7)
#define PON_PS_HOLD_TYPE_MASK            0x0fU
#define PON_PS_HOLD_TYPE_WARM_RESET      1U
#define PON_PS_HOLD_TYPE_SHUTDOWN        4U
#define PON_PS_HOLD_TYPE_HARD_RESET      7U

#define PON_PULL_CTL                     0x70U
#define PON_KPDPWR_PULL_UP               BIT(1)
#define PON_RESIN_PULL_UP                 BIT(0)

#define PON_DBC_CTL                      0x71U
#define PON_DBC_DELAY_MASK_GEN1          0x07U
#define PON_DBC_DELAY_MASK_GEN2          0x0fU
#define PON_DBC_SHIFT_GEN1               6U
#define PON_DBC_SHIFT_GEN2               14U
#define PON_DEFAULT_DEBOUNCE_US           15625U
#define PON_MAX_DEBOUNCE_US               2000000U

/* KPDPWR_N stage 2 reset in the PON PBS block, as the boot loader's PMIC library programs it. */
#define PON_PBS_KPDPWR_S1_TIMER          0x40U
#define PON_PBS_KPDPWR_S2_TIMER          0x41U
#define PON_PBS_KPDPWR_S2_TYPE           0x42U
#define PON_PBS_KPDPWR_S2_CTL2           0x43U
#define PON_S2_RESET_ENABLE              BIT(7)
#define PON_S2_TYPE_WARM_RESET           0x01U
/* Eight sleep-clock cycles at 32768 Hz between disabling and changing a reset. */
#define PON_S2_SETTLE_US                 250U

typedef struct pm8941_pwrkey_variant{
	uint8_t pull_up_bit;
	uint8_t status_bit;
	bool supports_ps_hold;
	bool supports_debounce;
	bool has_pon_pbs;
	bool warm_s2;
	bool wakeup_default;
	const char*name;
	const char*phys;
}pm8941_pwrkey_variant;

typedef struct pm8941_pwrkey{
	device*dev;
	spmi_device spmi;
	const pm8941_pwrkey_variant*variant;
	uint16_t base;
	uint16_t pon_pbs_base;
	unsigned irq;
	irq_type irq_type;
	uint8_t revision;
	uint8_t subtype;
	uint32_t code;
	uint32_t sw_debounce_us;
	uint64_t sw_debounce_end_us;
	task*irq_worker;
	completion irq_event;
	bool last_status;
	bool irq_pending;
	bool irq_stopping;
	bool worker_started;
	bool irq_registered;
	bool input_registered;
	bool notifier_registered;
	bool s2_changed;
	uint8_t s2_type;
	input_dev input;
}pm8941_pwrkey;

static bool pm8941_property_present(device*dev,const char*name){
	fdt tree=device_get_fdt(dev);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int pm8941_read(pm8941_pwrkey*pwrkey,uint16_t offset,uint8_t*value){
	if(unlikely(!pwrkey||!value||pwrkey->base>UINT16_MAX-offset))return EINVAL;
	return spmi_read(&pwrkey->spmi,(uint16_t)(pwrkey->base+offset),value,1);
}

static int pm8941_update(
	pm8941_pwrkey*pwrkey,
	uint16_t offset,
	uint8_t mask,
	uint8_t value
){
	if(unlikely(!pwrkey||pwrkey->base>UINT16_MAX-offset))return EINVAL;
	return spmi_update_bits(
		&pwrkey->spmi,
		(uint16_t)(pwrkey->base+offset),
		mask,
		value
	);
}

static uint64_t pm8941_time_us(void){
	uint64_t frequency=timer_read_freq(),ticks;
	if(!frequency)return 0;
	ticks=timer_read_tick();
	return (ticks/frequency)*1000000ULL+
		(ticks%frequency)*1000000ULL/frequency;
}

static void pm8941_report(pm8941_pwrkey*pwrkey,bool pressed){
	input_report_key(&pwrkey->input,pwrkey->code,pressed);
	input_sync(&pwrkey->input);
}

static int pm8941_process_event(pm8941_pwrkey*pwrkey){
	uint64_t now;
	uint8_t status;
	bool pressed;
	int r;
	now=pm8941_time_us();
	if(pwrkey->sw_debounce_us&&now&&now<pwrkey->sw_debounce_end_us)
		return 0;
	if((r=pm8941_read(pwrkey,PON_RT_STS,&status))!=0)return r;
	pressed=!!(status&pwrkey->variant->status_bit);
	if(pwrkey->sw_debounce_us&&!pressed&&now)
		pwrkey->sw_debounce_end_us=now+pwrkey->sw_debounce_us;
	/* Preserve a complete key sequence if firmware consumed the press edge. */
	if(!pwrkey->last_status&&!pressed)pm8941_report(pwrkey,true);
	pwrkey->last_status=pressed;
	pm8941_report(pwrkey,pressed);
	return 0;
}

static bool pm8941_pwrkey_irq(unsigned irq,void*arg){
	pm8941_pwrkey*pwrkey=arg;
	if(
		unlikely(
			!pwrkey||irq!=pwrkey->irq||
			__atomic_load_n(&pwrkey->irq_stopping,__ATOMIC_ACQUIRE)
		)
	)return false;
	irq_disable(irq);
	if(!__atomic_exchange_n(&pwrkey->irq_pending,true,__ATOMIC_ACQ_REL))
		complete(&pwrkey->irq_event);
	return true;
}

static int pm8941_irq_worker(void*arg){
	pm8941_pwrkey*pwrkey=arg;
	for(;;){
		int r;
		do{
			r=wait_for_completion_handoff(&pwrkey->irq_event);
		}while(r==EINTR);
		if(__atomic_load_n(&pwrkey->irq_stopping,__ATOMIC_ACQUIRE))break;
		if(r||!__atomic_exchange_n(&pwrkey->irq_pending,false,__ATOMIC_ACQ_REL))continue;
		if((r=pm8941_process_event(pwrkey))!=0)
			dev_warn(pwrkey->dev,"power-key status read failed: %s",strerror(r));
		if(!__atomic_load_n(&pwrkey->irq_stopping,__ATOMIC_ACQUIRE))
			irq_enable(pwrkey->irq);
	}
	return 0;
}

static int pm8941_start_worker(pm8941_pwrkey*pwrkey){
	int r;
	completion_init(&pwrkey->irq_event,"pm8941-pwrkey");
	__atomic_store_n(&pwrkey->irq_pending,false,__ATOMIC_RELEASE);
	__atomic_store_n(&pwrkey->irq_stopping,false,__ATOMIC_RELEASE);
	pwrkey->irq_worker=task_create_kernel_ex(
		pwrkey->variant->name,pm8941_irq_worker,pwrkey,
		TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!pwrkey->irq_worker))return errno?:ENOMEM;
	if((r=task_start(pwrkey->irq_worker))!=0){
		task_free(pwrkey->irq_worker);
		pwrkey->irq_worker=NULL;
		return r;
	}
	pwrkey->worker_started=true;
	return 0;
}

static int pm8941_stop_worker(pm8941_pwrkey*pwrkey){
	int r;
	if(!pwrkey||!pwrkey->irq_worker)return 0;
	__atomic_store_n(&pwrkey->irq_stopping,true,__ATOMIC_RELEASE);
	complete_all(&pwrkey->irq_event);
	if(!pwrkey->worker_started){
		task_free(pwrkey->irq_worker);
		pwrkey->irq_worker=NULL;
		return 0;
	}
	do{
		r=task_join(pwrkey->irq_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	pwrkey->irq_worker=NULL;
	pwrkey->worker_started=false;
	__atomic_store_n(&pwrkey->irq_pending,false,__ATOMIC_RELEASE);
	return 0;
}

static unsigned pm8941_floor_log2(uint64_t value){
	unsigned result=0;
	while(value>1U){
		value>>=1;
		result++;
	}
	return result;
}

static int pm8941_configure_debounce(
	pm8941_pwrkey*pwrkey,
	uint32_t requested_us
){
	uint64_t scaled;
	unsigned shift;
	uint8_t mask,value;
	if(!pwrkey->variant->supports_debounce)return 0;
	if(pwrkey->subtype>=PON_SUBTYPE_GEN2_PRIMARY){
		mask=PON_DBC_DELAY_MASK_GEN2;
		shift=PON_DBC_SHIFT_GEN2;
	}else{
		mask=PON_DBC_DELAY_MASK_GEN1;
		shift=PON_DBC_SHIFT_GEN1;
	}
	scaled=((uint64_t)requested_us<<shift)/1000000ULL;
	value=(uint8_t)MIN(pm8941_floor_log2(MAX(scaled,1ULL)),(unsigned)mask);
	return pm8941_update(pwrkey,PON_DBC_CTL,mask,value);
}

static int pm8941_load_sw_debounce(pm8941_pwrkey*pwrkey){
	uint16_t address;
	uint8_t value,mask;
	int r;
	if(pwrkey->variant->has_pon_pbs&&!pwrkey->pon_pbs_base){
		dev_warn(pwrkey->dev,"PON PBS address is missing; software debounce disabled");
		return 0;
	}
	address=pwrkey->pon_pbs_base?
		(uint16_t)(pwrkey->pon_pbs_base+PON_DBC_CTL):
		(uint16_t)(pwrkey->base+PON_DBC_CTL);
	if((r=spmi_read(&pwrkey->spmi,address,&value,1))!=0)return r;
	mask=pwrkey->subtype>=PON_SUBTYPE_GEN2_PRIMARY?
		PON_DBC_DELAY_MASK_GEN2:PON_DBC_DELAY_MASK_GEN1;
	pwrkey->sw_debounce_us=2000000U>>
		(mask-(value&mask));
	return 0;
}

static int pm8941_pbs_update(pm8941_pwrkey*pwrkey,uint16_t offset,uint8_t mask,uint8_t value){
	return spmi_update_bits(&pwrkey->spmi,(uint16_t)(pwrkey->pon_pbs_base+offset),mask,value);
}

/* The type is changed with the reset disabled, and the reset given back as it was. */
static int pm8941_set_s2_type(pm8941_pwrkey*pwrkey,uint8_t type){
	uint8_t control;
	int r;
	if((r=spmi_read(&pwrkey->spmi,(uint16_t)(pwrkey->pon_pbs_base+PON_PBS_KPDPWR_S2_CTL2),&control,1))!=0)return r;
	if(control&PON_S2_RESET_ENABLE){
		if((r=pm8941_pbs_update(pwrkey,PON_PBS_KPDPWR_S2_CTL2,PON_S2_RESET_ENABLE,0))!=0)return r;
		usleep(PON_S2_SETTLE_US);
	}
	r=pm8941_pbs_update(pwrkey,PON_PBS_KPDPWR_S2_TYPE,0xffU,type);
	usleep(PON_S2_SETTLE_US);
	if(control&PON_S2_RESET_ENABLE){
		int enable=pm8941_pbs_update(pwrkey,PON_PBS_KPDPWR_S2_CTL2,PON_S2_RESET_ENABLE,PON_S2_RESET_ENABLE);
		if(!r)r=enable;
	}
	return r;
}

/*
 * Opt-in: some firmware leaves the PON PBS write channel unmapped for the
 * kernel although the arbiter reports it as ours, and the write aborts.
 */
static uint32_t pon_warm_s2;
REGISTER_CMDLINE(pon_warm_s2){
	.key="pon_warm_s2=",.type=cmd_cb_unsigned,
	.target.uint32=&pon_warm_s2,.val_len=sizeof(pon_warm_s2),
	.max.uint32=1,
};

/*
 * A long press that resets the SoC warm keeps the download mode cookie, so a
 * hang held down on the power key lands in the memory dump.
 */
static void pm8941_warm_s2(pm8941_pwrkey*pwrkey){
	uint8_t timers[4];
	int r;
	if(!pon_warm_s2||!pwrkey->variant->warm_s2||!pwrkey->pon_pbs_base)return;
	if((r=spmi_read(&pwrkey->spmi,(uint16_t)(pwrkey->pon_pbs_base+PON_PBS_KPDPWR_S1_TIMER),timers,sizeof(timers)))!=0){
		dev_warn(pwrkey->dev,"cannot read the KPDPWR stage 2 reset: %s",strerror(r));
		return;
	}
	dev_info(
		pwrkey->dev,"KPDPWR stage 2 reset %s, timers %#x/%#x, type %#x",
		timers[3]&PON_S2_RESET_ENABLE?"enabled":"disabled",timers[0],timers[1],timers[2]
	);
	if(timers[2]==PON_S2_TYPE_WARM_RESET)return;
	if((r=pm8941_set_s2_type(pwrkey,PON_S2_TYPE_WARM_RESET))!=0){
		dev_warn(pwrkey->dev,"cannot make the KPDPWR stage 2 reset warm: %s",strerror(r));
		return;
	}
	pwrkey->s2_type=timers[2];
	pwrkey->s2_changed=true;
}

void pm8941_pwrkey_reboot_notify(kern_reboot_notify_data*data){
	pm8941_pwrkey*pwrkey=data?data->data:NULL;
	uint8_t enable_register,reset_type;
	int r;
	if(unlikely(!pwrkey))return;
	/* An orderly shutdown gives the long press its own reset back; a panic keeps it warm. */
	if(pwrkey->s2_changed&&!kern_panic_in_progress()&&(r=pm8941_set_s2_type(pwrkey,pwrkey->s2_type))!=0)
		dev_err(pwrkey->dev,"failed to restore the KPDPWR stage 2 reset: %s",strerror(r));
	if(!pwrkey->variant->supports_ps_hold)return;
	enable_register=pwrkey->revision?PON_PS_HOLD_RST_CTL2:
		PON_PS_HOLD_RST_CTL;
	if((r=pm8941_update(pwrkey,enable_register,PON_PS_HOLD_ENABLE,0))!=0)
		dev_err(
			pwrkey->dev,
			"failed to clear PS_HOLD reset enable: %s",
			strerror(r)
		);
	usleep(100);
	switch(data->mode){
		case REBOOT_HALT:
		case REBOOT_POWER_OFF:reset_type=PON_PS_HOLD_TYPE_SHUTDOWN;break;
		case REBOOT_REBOOT_WARM:reset_type=PON_PS_HOLD_TYPE_WARM_RESET;break;
		case REBOOT_REBOOT_COLD:reset_type=PON_PS_HOLD_TYPE_HARD_RESET;break;
		default:return;
	}
	r=pm8941_update(
		pwrkey,
		PON_PS_HOLD_RST_CTL,
		PON_PS_HOLD_TYPE_MASK,
		reset_type
	);
	if(r)
		dev_err(pwrkey->dev,"failed to set PS_HOLD reset type: %s",strerror(r));
	r=pm8941_update(
		pwrkey,
		enable_register,
		PON_PS_HOLD_ENABLE,
		PON_PS_HOLD_ENABLE
	);
	if(r)
		dev_err(pwrkey->dev,"failed to enable PS_HOLD reset: %s",strerror(r));
}

static int pm8941_load_addresses(pm8941_pwrkey*pwrkey){
	fdt tree=device_get_fdt(pwrkey->dev);
	of_node parent;
	uint32_t base;
	int parent_node;
	if(!tree)return EINVAL;
	parent_node=fdt_parent_offset(tree,pwrkey->dev->of.node);
	if(unlikely(parent_node<0))return EINVAL;
	parent=(of_node){.fdt=pwrkey->dev->of.fdt,.node=parent_node};
	if(of_read_u32_index(&parent,"reg",0,&base)!=0||base>UINT16_MAX||base>UINT16_MAX-PON_DBC_CTL)return EINVAL;
	pwrkey->base=(uint16_t)base;
	if(pwrkey->variant->has_pon_pbs&&of_read_u32_index(&parent,"reg",1,&base)==0){
		if(base>UINT16_MAX||base>UINT16_MAX-PON_DBC_CTL)return EINVAL;
		pwrkey->pon_pbs_base=(uint16_t)base;
	}
	return 0;
}

static int pm8941_cleanup(pm8941_pwrkey*pwrkey){
	int first=0,r;
	if(!pwrkey)return EINVAL;
	if(pwrkey->notifier_registered){
		r=kern_reboot_notify_unregister(
			REBOOT_PRIO_PRE,
			pm8941_pwrkey_reboot_notify,
			pwrkey
		);
		if(r&&r!=ENOENT)first=r;
		else pwrkey->notifier_registered=false;
	}
	__atomic_store_n(&pwrkey->irq_stopping,true,__ATOMIC_RELEASE);
	if(pwrkey->irq_registered){
		irq_disable(pwrkey->irq);
		r=irq_unregister_handler(pwrkey->irq,pm8941_pwrkey_irq,pwrkey);
		if(r&&r!=ENOENT){
			if(!first)first=r;
		}else pwrkey->irq_registered=false;
	}
	if((r=pm8941_stop_worker(pwrkey))!=0&&!first)first=r;
	if(pwrkey->input_registered&&!pwrkey->irq_registered&&!pwrkey->irq_worker){
		r=input_unregister_device(&pwrkey->input);
		if(r&&r!=ENOENT){
			if(!first)first=r;
		}else pwrkey->input_registered=false;
	}
	return first;
}

static int pm8941_pwrkey_probe(device*dev){
	pm8941_pwrkey*pwrkey;
	uint32_t requested_us=PON_DEFAULT_DEBOUNCE_US;
	uint8_t pull;
	int cleanup,r;
	if(unlikely(!dev||!(pwrkey=dev->data)||!dev->of.match))return EINVAL;
	pwrkey->variant=dev->of.match->data;
	if(unlikely(!pwrkey->variant))return EINVAL;
	pwrkey->dev=dev;
	if(of_read_u32(&dev->of,"debounce",&requested_us)!=0)
		requested_us=PON_DEFAULT_DEBOUNCE_US;
	if(!requested_us||requested_us>PON_MAX_DEBOUNCE_US)return EINVAL;
	if((r=spmi_device_init(dev,&pwrkey->spmi))!=0)return r;
	if((r=pm8941_load_addresses(pwrkey))!=0)return r;
	if((r=pm8941_read(pwrkey,PON_REV2,&pwrkey->revision))!=0)return r;
	if((r=pm8941_read(pwrkey,PON_SUBTYPE,&pwrkey->subtype))!=0)return r;
	if(of_read_u32(&dev->of,"linux,code",&pwrkey->code)!=0)
		pwrkey->code=KEY_POWER;
	if((r=pm8941_configure_debounce(pwrkey,requested_us))!=0)return r;
	if((r=pm8941_load_sw_debounce(pwrkey))!=0)return r;
	if(pwrkey->variant->pull_up_bit){
		pull=pm8941_property_present(dev,"bias-pull-up")?
			pwrkey->variant->pull_up_bit:0;
		r=pm8941_update(
			pwrkey,
			PON_PULL_CTL,
			pwrkey->variant->pull_up_bit,
			pull
		);
		if(r)return r;
	}
	memzero(&pwrkey->input,sizeof(pwrkey->input));
	pwrkey->input.name=pwrkey->variant->name;
	pwrkey->input.phys=pwrkey->variant->phys;
	pwrkey->input.dev=dev;
	pwrkey->input.driver_data=pwrkey;
	pwrkey->input.id.bustype=BUS_HOST;
	pwrkey->input.kind=INPUT_DEVICE_BUTTONS;
	if((r=input_set_capability(&pwrkey->input,EV_KEY,pwrkey->code))!=0)
		return r;
	if((r=of_irq_get(&dev->of,0,&pwrkey->irq,&pwrkey->irq_type))!=0)return r;
	if(pwrkey->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(pwrkey->irq,pwrkey->irq_type))!=0)return r;
	r=irq_register(
		pwrkey->irq,
		pm8941_pwrkey_irq,
		pwrkey,
		pwrkey->variant->name
	);
	if(r)goto fail;
	pwrkey->irq_registered=true;
	if((r=input_register_device(&pwrkey->input))!=0)goto fail;
	pwrkey->input_registered=true;
	r=input_power_policy_init();
	if(r&&r!=EEXIST)goto fail;
	pm8941_warm_s2(pwrkey);
	if(pwrkey->variant->supports_ps_hold||pwrkey->s2_changed){
		r=kern_reboot_notify_register(
			REBOOT_PRIO_PRE,
			pm8941_pwrkey_reboot_notify,
			pwrkey
		);
		if(r)goto fail;
		pwrkey->notifier_registered=true;
	}
	if((r=pm8941_start_worker(pwrkey))!=0)goto fail;
	irq_enable(pwrkey->irq);
	dev_info(
		dev,
		"%s at SID %u base %#x, IRQ %u, debounce %u us",
		pwrkey->variant->name,
		pwrkey->spmi.sid,
		pwrkey->base,
		pwrkey->irq,
		pwrkey->sw_debounce_us
	);
	return 0;
fail:
	cleanup=pm8941_cleanup(pwrkey);
	return cleanup?:r;
}

static int pm8941_pwrkey_remove(device*dev){
	pm8941_pwrkey*pwrkey=dev?dev->data:NULL;
	if(!pwrkey)return 0;
	return pm8941_cleanup(pwrkey);
}

static const pm8941_pwrkey_variant pwrkey_variant={
	.pull_up_bit=PON_KPDPWR_PULL_UP,
	.status_bit=PON_KPDPWR_N_SET,
	.supports_ps_hold=true,
	.supports_debounce=true,
	.has_pon_pbs=false,
	.wakeup_default=true,
	.name="pm8941_pwrkey",
	.phys="pm8941_pwrkey/input0",
};

static const pm8941_pwrkey_variant resin_variant={
	.pull_up_bit=PON_RESIN_PULL_UP,
	.status_bit=PON_RESIN_N_SET,
	.supports_ps_hold=true,
	.supports_debounce=true,
	.has_pon_pbs=false,
	.wakeup_default=false,
	.name="pm8941_resin",
	.phys="pm8941_resin/input0",
};

static const pm8941_pwrkey_variant gen3_pwrkey_variant={
	.status_bit=PON_GEN3_KPDPWR_N_SET,
	.supports_ps_hold=false,
	.supports_debounce=false,
	.has_pon_pbs=true,
	.warm_s2=true,
	.wakeup_default=true,
	.name="pmic_pwrkey",
	.phys="pmic_pwrkey/input0",
};

static const pm8941_pwrkey_variant gen3_resin_variant={
	.status_bit=PON_GEN3_RESIN_N_SET,
	.supports_ps_hold=false,
	.supports_debounce=false,
	.has_pon_pbs=true,
	.wakeup_default=false,
	.name="pmic_resin",
	.phys="pmic_resin/input0",
};

static of_match pm8941_pwrkey_matches[]={
	{"qcom,pm8941-pwrkey",&pwrkey_variant},
	{"qcom,pm8941-resin",&resin_variant},
	{"qcom,pmk8350-pwrkey",&gen3_pwrkey_variant},
	{"qcom,pmk8350-resin",&gen3_resin_variant},
	{"qcom,pmm8654au-pwrkey",&gen3_pwrkey_variant},
	{"qcom,pmm8654au-resin",&gen3_resin_variant},
	{NULL,NULL},
};

static driver pm8941_pwrkey_driver={
	.id="pm8941-pwrkey",
	.name="Qualcomm PMIC PON power key",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(pm8941_pwrkey),
	.probe=pm8941_pwrkey_probe,
	.remove=pm8941_pwrkey_remove,
	.of=pm8941_pwrkey_matches,
	.features={
		.irq=true,
	},
};
REGISTER_DRIVER(pm8941_pwrkey_driver);
