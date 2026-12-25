/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * X-Powers AXP313A/AXP323 regulator support, adapted from Linux axp20x.
 */

#define TAG "axp313a"
#include "axp313a-regulator.h"

#define AXP_RANGE(_min,_first,_last,_step) \
	{(_min),(_first),(_last),(_step)}

static const axp313a_range axp313a_dcdc1_ranges[]={
	AXP_RANGE(500000,0,70,10000),
	AXP_RANGE(1220000,71,87,20000),
	AXP_RANGE(1600000,88,106,100000),
};
static const axp313a_range axp313a_dcdc2_ranges[]={
	AXP_RANGE(500000,0,70,10000),
	AXP_RANGE(1220000,71,87,20000),
};
/* Values above selector 87 are documented by the BSP and verified in Linux. */
static const axp313a_range axp313a_dcdc3_ranges[]={
	AXP_RANGE(500000,0,70,10000),
	AXP_RANGE(1220000,71,102,20000),
};
static const axp313a_range axp313a_ldo_ranges[]={
	AXP_RANGE(500000,0,30,100000),
};
static const axp313a_range axp313a_rtc_ranges[]={
	AXP_RANGE(1800000,0,0,0),
};

const axp313a_rail_info axp313a_rails[]={
	{"dcdc1","vin1",axp313a_dcdc1_ranges,ARRAY_SIZE(axp313a_dcdc1_ranges),AXP313A_DCDC1_CONTROL,AXP313A_DCDC_VSEL_MASK,BIT(0),107,0},
	{"dcdc2","vin2",axp313a_dcdc2_ranges,ARRAY_SIZE(axp313a_dcdc2_ranges),AXP313A_DCDC2_CONTROL,AXP313A_DCDC_VSEL_MASK,BIT(1),88,0},
	{"dcdc3","vin3",axp313a_dcdc3_ranges,ARRAY_SIZE(axp313a_dcdc3_ranges),AXP313A_DCDC3_CONTROL,AXP313A_DCDC_VSEL_MASK,BIT(2),103,0},
	{"aldo1","vin1",axp313a_ldo_ranges,ARRAY_SIZE(axp313a_ldo_ranges),AXP313A_ALDO1_CONTROL,AXP313A_LDO_VSEL_MASK,BIT(3),31,0},
	{"dldo1","vin1",axp313a_ldo_ranges,ARRAY_SIZE(axp313a_ldo_ranges),AXP313A_DLDO1_CONTROL,AXP313A_LDO_VSEL_MASK,BIT(4),31,0},
	{"rtc-ldo","vin1",axp313a_rtc_ranges,ARRAY_SIZE(axp313a_rtc_ranges),0,0,0,1,1800000},
};

static int axp313a_read_unlocked(axp313a_data*data,uint8_t reg,uint8_t*value){
	return i2c_smbus_read_byte_data(data->client,reg,value);
}

static int axp313a_write_unlocked(axp313a_data*data,uint8_t reg,uint8_t value){
	return i2c_smbus_write_byte_data(data->client,reg,value);
}

int axp313a_read(axp313a_data*data,uint8_t reg,uint8_t*value){
	int r;
	if(unlikely(!data||!value))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	r=axp313a_read_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

static int axp313a_write(axp313a_data*data,uint8_t reg,uint8_t value){
	int r;
	if(unlikely(!data))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	r=axp313a_write_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

static int axp313a_update_bits(axp313a_data*data,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old,new_value;
	int r;
	if(unlikely(!data||!mask))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	if(!(r=axp313a_read_unlocked(data,reg,&old))){
		new_value=(old&~mask)|(value&mask);
		if(new_value!=old)r=axp313a_write_unlocked(data,reg,new_value);
	}
	mutex_unlock(&data->lock);
	return r;
}

int axp313a_init_irqs(axp313a_data*data){
	int r;
	/* Start with every source masked and acknowledge all documented bits. */
	if((r=axp313a_write_unlocked(data,AXP313A_IRQ_ENABLE,0))!=0)return r;
	return axp313a_write_unlocked(data,AXP313A_IRQ_STATE,AXP313A_IRQ_VALID);
}

static bool axp313a_has_parent_irq(const axp313a_data*data){
	fdt tree=data?of_node_get_fdt((of_node*)&data->node):NULL;
	return tree&&(fdt_getprop(tree,data->node.node,"interrupts",NULL)||
		fdt_getprop(tree,data->node.node,"interrupts-extended",NULL));
}

static void axp313a_report_pek(axp313a_data*data,bool pressed){
	if(!data||!data->pek_input_registered)return;
	input_report_key(&data->pek_input,KEY_POWER,pressed);
	input_sync(&data->pek_input);
	data->pek_pressed=pressed;
}

static int axp313a_process_pek(axp313a_data*data){
	uint8_t status,pending;
	int r;
	if((r=axp313a_read(data,AXP313A_IRQ_STATE,&status))!=0)return r;
	pending=status&AXP313A_IRQ_PEK_EVENTS;
	if(pending&&(r=axp313a_write(data,AXP313A_IRQ_STATE,pending))!=0)return r;
	/* The key is active low: falling is press, rising is release. */
	if(pending&AXP313A_IRQ_PEK_FALL){
		if(!data->pek_pressed)axp313a_report_pek(data,true);
	}
	if(pending&AXP313A_IRQ_PEK_RISE){
		/* Preserve a complete sequence if firmware consumed the press edge. */
		if(!data->pek_pressed)axp313a_report_pek(data,true);
		axp313a_report_pek(data,false);
	}
	/* SHORT/LONG are classification IRQs, not extra key transitions. */
	if(pending&AXP313A_IRQ_PEK_SHORT)
		dev_dbg(data->dev,"PEK short-press status");
	if(pending&AXP313A_IRQ_PEK_LONG)
		dev_dbg(data->dev,"PEK long-press status");
	return 0;
}

static bool axp313a_pek_irq(unsigned irq,void*argument){
	axp313a_data*data=argument;
	if(!data||irq!=data->pek_irq||__atomic_load_n(&data->pek_stopping,__ATOMIC_ACQUIRE))return false;
	if(!__atomic_exchange_n(&data->pek_pending,true,__ATOMIC_ACQ_REL)){
		irq_disable(irq);
		complete(&data->pek_event);
	}
	return true;
}

static int axp313a_pek_worker(void*argument){
	axp313a_data*data=argument;
	while(!__atomic_load_n(&data->pek_stopping,__ATOMIC_ACQUIRE)){
		int r;
		do{
			r=wait_for_completion(&data->pek_event);
		}while(r==EINTR);
		if(__atomic_load_n(&data->pek_stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		for(unsigned retry=0;retry<3U;retry++){
			r=axp313a_process_pek(data);
			if(!r)break;
			usleep(1000);
		}
		if(r){
			dev_warn(data->dev,"PEK status read failed: %s; masking PEK IRQs",strerror(r));
			if(axp313a_update_bits(data,AXP313A_IRQ_ENABLE,AXP313A_IRQ_PEK_EDGES,0)==0)data->pek_hw_enabled=false;
		}
		__atomic_store_n(&data->pek_pending,false,__ATOMIC_RELEASE);
		if(data->pek_irq_registered&&!__atomic_load_n(&data->pek_stopping,__ATOMIC_ACQUIRE))
			irq_enable(data->pek_irq);
	}
	return 0;
}

int axp313a_stop_pek(axp313a_data*data){
	int first=0,r;
	if(!data)return 0;
	__atomic_store_n(&data->pek_stopping,true,__ATOMIC_RELEASE);
	if(data->pek_irq_registered){
		irq_disable(data->pek_irq);
		r=irq_unregister_handler(data->pek_irq,axp313a_pek_irq,data);
		if(r==ENOENT)r=0;
		if(r&&!first)first=r;
		if(!r)data->pek_irq_registered=false;
	}
	if(data->pek_hw_enabled){
		r=axp313a_update_bits(data,AXP313A_IRQ_ENABLE,AXP313A_IRQ_PEK_EDGES,0);
		if(r&&!first)first=r;
		if(!r)data->pek_hw_enabled=false;
	}
	if(data->pek_worker){
		complete_all(&data->pek_event);
		if(data->pek_worker_started){
			do{
				r=task_join(data->pek_worker,NULL);
			}while(r==EINTR);
			if(r&&!first)first=r;
			if(!r)data->pek_worker=NULL,data->pek_worker_started=false;
		}else task_free(data->pek_worker),data->pek_worker=NULL;
	}
	if(first)return first;
	if(data->pek_pressed)axp313a_report_pek(data,false);
	if(data->pek_input_registered){
		if((r=input_unregister_device(&data->pek_input))!=0)return r;
		data->pek_input_registered=false;
	}
	return 0;
}

int axp313a_start_pek(axp313a_data*data){
	int r;
	if(!axp313a_has_parent_irq(data)){
		dev_warn(data->dev,"AXP PEK input unavailable: no parent interrupt");
		return 0;
	}
	if((r=of_irq_get(&data->node,0,&data->pek_irq,&data->pek_irq_type))!=0)return r;
	completion_init(&data->pek_event,"axp313a-pek");
	memzero(&data->pek_input,sizeof(data->pek_input));
	data->pek_input.name="axp313a-pek";
	data->pek_input.phys="axp313a-pek/input0";
	data->pek_input.dev=data->dev;
	data->pek_input.driver_data=data;
	data->pek_input.id.bustype=BUS_I2C;
	data->pek_input.id.vendor=0x313a;
	data->pek_input.id.product=(uint16_t)data->variant;
	data->pek_input.id.version=1;
	data->pek_input.kind=INPUT_DEVICE_BUTTONS;
	if((r=input_set_capability(&data->pek_input,EV_KEY,KEY_POWER))!=0)return r;
	if((r=input_register_device(&data->pek_input))!=0)return r;
	data->pek_input_registered=true;
	r=input_power_policy_init();
	if(r&&r!=EEXIST)return r;
	data->pek_worker=task_create_kernel_ex("axp313a-pek",axp313a_pek_worker,data,TASK_PRIORITY_DEFAULT,false);
	if(!data->pek_worker)return errno?:ENOMEM;
	if((r=task_start(data->pek_worker))!=0)return r;
	data->pek_worker_started=true;
	if((r=irq_register(data->pek_irq,axp313a_pek_irq,data,"axp313a-pek"))!=0)return r;
	data->pek_irq_registered=true;
	if(data->pek_irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(data->pek_irq,data->pek_irq_type))!=0&&r!=ENOTSUP)
		return r;
	if((r=axp313a_write(data,AXP313A_IRQ_STATE,AXP313A_IRQ_PEK_EVENTS))!=0)return r;
	if((r=axp313a_update_bits(data,AXP313A_IRQ_ENABLE,AXP313A_IRQ_PEK_EDGES,AXP313A_IRQ_PEK_EDGES))!=0)return r;
	data->pek_hw_enabled=true;
	irq_enable(data->pek_irq);
	dev_info(data->dev,"registered AXP313A-family PEK input on IRQ %u",data->pek_irq);
	return 0;
}

static void axp313a_reboot_notify(kern_reboot_notify_data*notify){
	axp313a_data*data=notify?notify->data:NULL;
	int r;
	if(!data||notify->mode!=REBOOT_POWER_OFF)return;
	r=axp313a_update_bits(data,AXP313A_SHUTDOWN_CONTROL,BIT(7),BIT(7));
	if(r)dev_err(data->dev,"PMIC power-off request failed: %s",strerror(r));
}

int axp313a_register_poweroff(axp313a_data*data){
	int r;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_ACTION,axp313a_reboot_notify,data))!=0)return r;
	data->reboot_registered=true;
	return 0;
}

int axp313a_unregister_poweroff(axp313a_data*data){
	int r;
	if(!data||!data->reboot_registered)return 0;
	r=kern_reboot_notify_unregister(REBOOT_PRIO_ACTION,axp313a_reboot_notify,data);
	if(r&&r!=ENOENT)return r;
	data->reboot_registered=false;
	return 0;
}

static axp313a_rail*axp313a_rdev_to_rail(regulator_dev*rdev){
	return regulator_get_drvdata(rdev);
}

static int axp313a_enable(regulator_dev*rdev){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->enable_mask)return 0;
	return axp313a_update_bits(rail->pmic,AXP313A_OUTPUT_CONTROL,rail->info->enable_mask,rail->info->enable_mask);
}

static int axp313a_disable(regulator_dev*rdev){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->enable_mask)return EPERM;
	return axp313a_update_bits(rail->pmic,AXP313A_OUTPUT_CONTROL,rail->info->enable_mask,0);
}

static int axp313a_is_enabled(regulator_dev*rdev){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->info))return -EINVAL;
	if(!rail->info->enable_mask)return 1;
	if((r=axp313a_read(rail->pmic,AXP313A_OUTPUT_CONTROL,&value))!=0)return -r;
	return !!(value&rail->info->enable_mask);
}

static int axp313a_list_voltage(regulator_dev*rdev,unsigned selector){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	const axp313a_rail_info*info;
	uint64_t voltage;
	if(unlikely(!rail||!(info=rail->info)||selector>=info->n_voltages))
		return -EINVAL;
	for(unsigned i=0;i<info->range_count;i++){
		const axp313a_range*range=&info->ranges[i];
		if(selector<range->min_sel||selector>range->max_sel)continue;
		voltage=(uint64_t)range->min_uV+
			(uint64_t)(selector-range->min_sel)*range->step_uV;
		return voltage>INT_MAX?-ERANGE:(int)voltage;
	}
	return -EINVAL;
}

static int axp313a_get_voltage_sel(regulator_dev*rdev){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->info))return -EINVAL;
	if(!rail->info->voltage_mask)return 0;
	if((r=axp313a_read(rail->pmic,rail->info->voltage_reg,&value))!=0)return -r;
	value&=rail->info->voltage_mask;
	return value<rail->info->n_voltages?value:-ERANGE;
}

static int axp313a_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	axp313a_rail*rail=axp313a_rdev_to_rail(rdev);
	if(unlikely(!rail||!rail->info||selector>=rail->info->n_voltages))
		return EINVAL;
	if(!rail->info->voltage_mask)return selector?EINVAL:0;
	return axp313a_update_bits(rail->pmic,rail->info->voltage_reg,rail->info->voltage_mask,(uint8_t)selector);
}

const regulator_ops axp313a_ops={
	.enable=axp313a_enable,
	.disable=axp313a_disable,
	.is_enabled=axp313a_is_enabled,
	.list_voltage=axp313a_list_voltage,
	.get_voltage_sel=axp313a_get_voltage_sel,
	.set_voltage_sel=axp313a_set_voltage_sel,
};
