/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Small Linux-compatible power-supply class shared by PMIC and gauge drivers. */

#define TAG "power-supply"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/power/power_supply.h>
#include"supply-private.h"

static spinlock power_supply_lock=spinlock_initiator;
static power_supply*power_supplies;
static unsigned usb_granted;
static char usb_grant_target[64];
static work_struct usb_grant_work;
static bool usb_grant_ready;

static bool usb_grant_listens(const power_supply*psy,const char*target){
	return psy->registered&&!psy->removing&&(!target||!strcmp(psy->desc->name,target));
}

/* Like Linux dwc3 with usb-psy-name: a named plain supply's input limit follows the grant. */
static void usb_grant_apply(work_struct*work){
	power_supply*psy;
	unsigned milliamps;
	(void)work;
	uintn_t flags=spinlock_lock_irqsave(&power_supply_lock);
	milliamps=usb_granted;
	for(psy=power_supplies;psy;psy=psy->next)
		if(usb_grant_target[0]&&usb_grant_listens(psy,usb_grant_target)&&!psy->desc->usb_grant)
			break;
	/* The reference keeps an unregister from freeing it under the setter. */
	if(psy)psy->users++;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	if(!psy)return;
	union power_supply_propval value={.intval=(int)(milliamps*1000U)};
	(void)power_supply_set_property(psy,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,&value);
	power_supply_put(psy);
}

/* A charger with usb_grant applies its own policy; a plain named supply only gets a limit. */
void power_supply_usb_grant(const char*target,unsigned milliamps){
	bool plain=false;
	uintn_t flags=spinlock_lock_irqsave(&power_supply_lock);
	if(!usb_grant_ready){
		INIT_WORK(&usb_grant_work,usb_grant_apply);
		usb_grant_ready=true;
	}
	__atomic_store_n(&usb_granted,milliamps,__ATOMIC_RELEASE);
	strlcpy(usb_grant_target,target?target:"",sizeof(usb_grant_target));
	for(power_supply*psy=power_supplies;psy;psy=psy->next){
		if(!usb_grant_listens(psy,target))continue;
		if(psy->desc->usb_grant)psy->desc->usb_grant(psy,milliamps);
		else if(target)plain=true;
	}
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	if(plain)schedule_work(&usb_grant_work);
}

unsigned power_supply_usb_grant_get(void){
	return __atomic_load_n(&usb_granted,__ATOMIC_ACQUIRE);
}

static bool power_supply_has_property(const power_supply_desc*desc,enum power_supply_property property){
	if(!desc)return false;
	for(size_t i=0;i<desc->num_properties;i++)
		if(desc->properties[i]==property)return true;
	return false;
}

power_supply*power_supply_register(device*dev,const power_supply_desc*desc,const power_supply_config*config){
	power_supply*psy,*iter;
	uintn_t flags;
	if(unlikely(!desc||!desc->name||!*desc->name||!desc->get_property||(!desc->properties&&desc->num_properties))){
		errno=EINVAL;
		return NULL;
	}
	if(unlikely(!(psy=zalloc(sizeof(*psy))))){
		errno=ENOMEM;
		return NULL;
	}
	psy->desc=desc;
	psy->dev=config&&config->dev?config->dev:dev;
	psy->driver_data=config?config->driver_data:NULL;
	if(config&&config->of_node)psy->of_node=config->of_node;
	else if(dev)psy->of_node=&dev->of;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	for(iter=power_supplies;iter;iter=iter->next)
		if(iter->registered&&!strcmp(iter->desc->name,desc->name))break;
	if(iter){
		spinlock_unlock_irqrestore(&power_supply_lock,flags);
		free(psy);
		errno=EEXIST;
		return NULL;
	}
	psy->next=power_supplies;
	power_supplies=psy;
	psy->registered=true;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	/* The supply works without its files; user space just cannot see it. */
	{
		int r=power_supply_sysfs_add(psy);
		if(r)log_warn("%s: cannot publish in sysfs: %s",desc->name,strerror(r));
	}
	power_supply_ipcbus_register(psy);
	return psy;
}

int power_supply_unregister(power_supply*psy){
	power_supply**link;
	uintn_t flags;
	int r;
	if(unlikely(!psy))return EINVAL;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	if(psy->users){
		spinlock_unlock_irqrestore(&power_supply_lock,flags);
		return EBUSY;
	}
	psy->removing=true;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	/* An open file still reads through the supply, which therefore stays. */
	if((r=power_supply_sysfs_remove(psy))!=0){
		flags=spinlock_lock_irqsave(&power_supply_lock);
		psy->removing=false;
		spinlock_unlock_irqrestore(&power_supply_lock,flags);
		return r;
	}
	power_supply_ipcbus_unregister(psy);
	flags=spinlock_lock_irqsave(&power_supply_lock);
	for(link=&power_supplies;*link&&*link!=psy;link=&(*link)->next);
	if(!*link||!psy->registered){
		spinlock_unlock_irqrestore(&power_supply_lock,flags);
		return ENOENT;
	}
	*link=psy->next;
	psy->next=NULL;
	psy->registered=false;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	free(psy);
	return 0;
}

/* Property reads may sleep; keep the list cursor pinned across the callback. */
void power_supply_for_each(void (*visit)(power_supply *, void *), void *data)
{
	uintn_t flags = spinlock_lock_irqsave(&power_supply_lock);
	power_supply *psy = power_supplies;

	while (psy) {
		if (!psy->removing) {
			psy->users++;
			spinlock_unlock_irqrestore(&power_supply_lock, flags);
			visit(psy, data);
			flags = spinlock_lock_irqsave(&power_supply_lock);
			psy->users--;
		}
		psy = psy->next;
	}
	spinlock_unlock_irqrestore(&power_supply_lock, flags);
}

power_supply*power_supply_find_by_name(const char*name){
	power_supply*psy=NULL;
	uintn_t flags;
	if(unlikely(!name))return NULL;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	for(psy=power_supplies;psy;psy=psy->next)
		if(psy->registered&&!strcmp(psy->desc->name,name))break;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	return psy;
}

power_supply*power_supply_get_by_node(const of_node*node){
	power_supply*psy;
	uintn_t flags;
	if(!node)return NULL;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	for(psy=power_supplies;psy;psy=psy->next){
		if(!psy->registered||psy->removing||!psy->of_node)continue;
		if(psy->of_node->fdt&&node->fdt&&*psy->of_node->fdt==*node->fdt&&psy->of_node->node==node->node){
			psy->users++;
			break;
		}
	}
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	return psy;
}

void power_supply_put(power_supply*psy){
	uintn_t flags;
	if(!psy)return;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	assert(psy->users);
	psy->users--;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
}

int power_supply_set_current_split(power_supply*main,power_supply*parallel,int total_ua,int parallel_ua){
	union power_supply_propval value={.intval=1};
	int r;
	if(!main||!parallel||!main->registered||!parallel->registered||main==parallel||
		total_ua<0||parallel_ua<0||parallel_ua>total_ua)return EINVAL;
	/* Stop the secondary before increasing either branch's allocation. */
	if((r=power_supply_set_property(parallel,POWER_SUPPLY_PROP_INPUT_SUSPEND,&value))!=0)return r;
	value.intval=total_ua-parallel_ua;
	r=main->desc->set_charge_current?main->desc->set_charge_current(main,value.intval):
		power_supply_set_property(main,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,&value);
	if(r)return r;
	value.intval=parallel_ua;
	if((r=power_supply_set_property(parallel,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,&value))!=0)return r;
	if(parallel_ua){
		value.intval=0;
		if((r=power_supply_set_property(parallel,POWER_SUPPLY_PROP_INPUT_SUSPEND,&value))!=0)return r;
	}
	return 0;
}

int power_supply_set_charge_voltage(power_supply*psy,unsigned microvolt){
	union power_supply_propval value={.intval=(int)microvolt};
	if(!psy||!psy->registered)return EINVAL;
	if(psy->desc->set_charge_voltage)return psy->desc->set_charge_voltage(psy,microvolt);
	return power_supply_set_property(psy,POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,&value);
}

int power_supply_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	if(unlikely(!psy||!psy->registered||!value))return EINVAL;
	if(!power_supply_has_property(psy->desc,property))return ENOTSUP;
	return psy->desc->get_property(psy,property,value);
}

int power_supply_property_is_writeable(power_supply*psy,enum power_supply_property property){
	if(unlikely(!psy||!psy->registered))return EINVAL;
	if(!power_supply_has_property(psy->desc,property)||!psy->desc->set_property)
		return 0;
	if(psy->desc->property_is_writeable)
		return psy->desc->property_is_writeable(psy,property);
	return 1;
}

int power_supply_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	int writable;
	if(unlikely(!psy||!psy->registered||!value))return EINVAL;
	writable=power_supply_property_is_writeable(psy,property);
	if(writable<0)return writable;
	if(!writable)return EPERM;
	return psy->desc->set_property(psy,property,value);
}

void power_supply_changed(power_supply*psy){
	uintn_t flags;
	if(!psy)return;
	flags=spinlock_lock_irqsave(&power_supply_lock);
	if(psy->registered)psy->change_generation++;
	spinlock_unlock_irqrestore(&power_supply_lock,flags);
	power_supply_ipcbus_changed(psy);
}

void*power_supply_get_drvdata(power_supply*psy){
	return psy?psy->driver_data:NULL;
}

static void power_supply_info_read(of_node*node,const char*name,int*value){
	uint32_t raw;
	if(!of_read_u32(node,name,&raw))*value=raw>INT_MAX?INT_MAX:(int)raw;
}

int power_supply_get_battery_info(power_supply*psy,power_supply_battery_info**out){
	power_supply_battery_info*info;
	of_phandle_args battery;
	of_node node;
	if(unlikely(!psy||!out))return EINVAL;
	if(!psy->of_node)return ENODEV;
	node=*psy->of_node;
	if(!of_parse_phandle_with_fixed_args(psy->of_node,"monitored-battery",0,0,&battery))node=battery.node;
	if(unlikely(!(info=malloc(sizeof(*info)))))return ENOMEM;
	*info=(power_supply_battery_info){
		.technology=POWER_SUPPLY_TECHNOLOGY_UNKNOWN,
		.charge_full_design_uah=-1,
		.charge_empty_design_uah=-1,
		.energy_full_design_uwh=-1,
		.voltage_min_design_uv=-1,
		.voltage_max_design_uv=-1,
		.constant_charge_current_max_ua=-1,
		.constant_charge_voltage_max_uv=-1,
		.charge_term_current_ua=-1,
	};
	power_supply_info_read(&node,"charge-full-design-microamp-hours",&info->charge_full_design_uah);
	power_supply_info_read(&node,"charge-empty-design-microamp-hours",&info->charge_empty_design_uah);
	power_supply_info_read(&node,"energy-full-design-microwatt-hours",&info->energy_full_design_uwh);
	power_supply_info_read(&node,"voltage-min-design-microvolt",&info->voltage_min_design_uv);
	power_supply_info_read(&node,"voltage-max-design-microvolt",&info->voltage_max_design_uv);
	power_supply_info_read(&node,"constant-charge-current-max-microamp",&info->constant_charge_current_max_ua);
	power_supply_info_read(&node,"constant-charge-voltage-max-microvolt",&info->constant_charge_voltage_max_uv);
	power_supply_info_read(&node,"charge-term-current-microamp",&info->charge_term_current_ua);
	*out=info;
	return 0;
}

void power_supply_put_battery_info(power_supply*psy,power_supply_battery_info*info){
	(void)psy;
	free(info);
}
