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

static bool constructor_run=false;
static bool task_init_run=false;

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
	FOREACH_INITDATA(INITDATA_TASK_INIT,l)
		((constructor)l.data->value)();
}

size_t initdata_get_count(void){
	uintn_t end=(uintn_t)&initdata_end;
	uintn_t start=(uintn_t)&initdata_start;
	return (size_t)((end-start)/sizeof(initdata_item));
}

initdata_item*initdata_get_item(size_t index){
	initdata_item*entries=(initdata_item*)&initdata_start;
	if(index>=initdata_get_count())return NULL;
	return &entries[index];
}
