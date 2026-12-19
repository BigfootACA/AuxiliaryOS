/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel constructor support
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/debugging.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/core/boot.h>

static bool constructor_run=false;
static bool task_init_run=false;
static bool probe_init_run=false;
static bool initcall_debug;

REGISTER_CMDLINE(initcall_debug) {
	.key = "initcall_debug",
	.type = cmd_cb_bool,
	.target.boolean = &initcall_debug,
	.val_len = sizeof(initcall_debug),
};

void initdata_run_constructor(void){
	if(unlikely(constructor_run))return;
	FOREACH_INITDATA(INITDATA_FUNC_CONSTRUCTOR,l)
		((constructor)l.data->value)();
	PANIC_IF(!constructor_run,"Bad .init.data constructor");
}

static void first_init(void){
	constructor_run=true;
}
KERNEL_CONSTRUCTOR(first_init);

void initdata_run_task_init(void){
	if(unlikely(task_init_run))return;
	task_init_run=true;
	FOREACH_INITDATA(INITDATA_TASK_INIT, l) {
		if (initcall_debug)
			log_debug("initcall task begin index=%zu fn=%p", l.i, l.data->value);
		((constructor)l.data->value)();
		if (initcall_debug)
			log_debug("initcall task end index=%zu fn=%p", l.i, l.data->value);
	}
}

void initdata_run_probe_init(void){
	if(unlikely(probe_init_run))return;
	probe_init_run=true;
	FOREACH_INITDATA(INITDATA_PROBE_INIT,l){
		if(initcall_debug)
			log_debug("initcall probe begin index=%zu fn=%p",l.i,l.data->value);
		((constructor)l.data->value)();
		if(initcall_debug)
			log_debug("initcall probe end index=%zu fn=%p",l.i,l.data->value);
	}
}

size_t initdata_get_count(void){
	uintn_t end=(uintn_t)&initdata_end;
	uintn_t start=(uintn_t)&initdata_start;
	if ((end - start) % sizeof(initdata_item))
		return 0;
	return (size_t)((end-start)/sizeof(initdata_item));
}

initdata_item*initdata_get_item(size_t index){
	static initdata_item inactive;
	initdata_item*entries=(initdata_item*)&initdata_start;
	if(index>=initdata_get_count())return NULL;
	if (entries[index].normal_boot_only && kernel_charger_mode())
		return &inactive;
	return &entries[index];
}
