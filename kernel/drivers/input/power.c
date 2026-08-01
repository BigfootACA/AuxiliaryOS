/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/reboot.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/input.h>
#include<platform.h>

static void input_power_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev,(void)data;
	if(type==EV_KEY&&code==KEY_POWER&&value==1)
		kern_reboot(REBOOT_POWER_OFF);
}

static input_handler input_power_handler={
	.event=input_power_event,
};

int input_power_policy_init(void){
	return input_register_handler(&input_power_handler);
}
