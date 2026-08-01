/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/spinlock.h>
#include<kernel/input.h>
#include<platform.h>

static input_handler*input_handlers;
static spinlock input_lock=spinlock_initiator;

int input_register_device(input_dev*dev){
	if(unlikely(!dev||!dev->name||dev->registered))return EINVAL;
	dev->registered=true;
	return 0;
}

int input_unregister_device(input_dev*dev){
	if(unlikely(!dev||!dev->registered))return EINVAL;
	dev->registered=false;
	return 0;
}

int input_register_handler(input_handler*handler){
	input_handler*it;
	if(unlikely(!handler||!handler->event))return EINVAL;
	spinlock_lock(&input_lock);
	for(it=input_handlers;it;it=it->next)if(it==handler)break;
	if(it||handler->registered){
		spinlock_unlock(&input_lock);
		return EEXIST;
	}
	handler->next=input_handlers,input_handlers=handler,handler->registered=true;
	spinlock_unlock(&input_lock);
	return 0;
}

int input_unregister_handler(input_handler*handler){
	input_handler**at;
	if(unlikely(!handler))return EINVAL;
	spinlock_lock(&input_lock);
	for(at=&input_handlers;*at&&*at!=handler;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&input_lock);
		return ENOENT;
	}
	*at=handler->next,handler->next=NULL,handler->registered=false;
	spinlock_unlock(&input_lock);
	return 0;
}

void input_event(input_dev*dev,unsigned type,unsigned code,int value){
	input_handler*handler;
	if(unlikely(!dev||!dev->registered))return;
	spinlock_lock(&input_lock);
	handler=input_handlers;
	spinlock_unlock(&input_lock);
	for(;handler;handler=handler->next)
		handler->event(dev,type,code,value,handler->data);
}

void input_report_key(input_dev*dev,unsigned code,bool pressed){
	input_event(dev,EV_KEY,code,pressed?1:0);
}

void input_sync(input_dev*dev){input_event(dev,EV_SYN,SYN_REPORT,0);}
void*input_get_drvdata(input_dev*dev){return dev?dev->driver_data:NULL;}
