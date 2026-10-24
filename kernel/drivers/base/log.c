/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device logger implements
 *
 */

#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdarg.h>
#include<stdlib.h>
#include<stdint.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>

void dev_print(const device*dev,log_level level,const char*str){
	if(unlikely(!dev||!str))return;
	log_printf(level,"%s: %s",dev->id,str);
}

void dev_vprintf(const device*dev,log_level level,const char*fmt,va_list va){
	char*buffer=NULL;
	if(unlikely(!dev||!fmt)||!log_level_enabled(level))return;
	vasprintf(&buffer,fmt,va);
	if(unlikely(!buffer))return;
	dev_print(dev,level,buffer);
	free(buffer);
}

void dev_printf(const device*dev,log_level level,const char*fmt,...){
	va_list va;
	if(unlikely(!dev||!fmt))return;
	va_start(va,fmt);
	dev_vprintf(dev,level,fmt,va);
	va_end(va);
}
