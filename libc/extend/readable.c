/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Size readable string generate
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdio.h>
#include<stddef.h>
#include<string.h>
#include<readable.h>

const char*size_units_b[]={"B","KB","MB","GB","TB","PB","EB","ZB","YB",NULL};
const char*size_units_ib[]={"B","KiB","MiB","GiB","TiB","PiB","EiB","ZiB","YiB",NULL};
const char*size_units_ibs[]={"B/s","KiB/s","MiB/s","GiB/s","TiB/s","PiB/s","EiB/s","ZiB/s","YiB/s",NULL};
const char*size_units_hz[]={"Hz","KHz","MHz","GHz","THz","PHz","EHz","ZHz","YHz",NULL};

const char*readable_int_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk){
	int unit=0;
	if(unlikely(!buf||len<=0||!units))return NULL;
	memzero(buf,len);
	if(val==0)return strncpy(buf,"0",len-1);
	while((val>=blk)&&units[unit+1])val/=blk,unit++;
	snprintf(buf,len-1,"%"FMT_U64" %s",val,units[unit]);
	return buf;
}

#if defined(CONFIG_DISABLE_FLOAT) && CONFIG_DISABLE_FLOAT
const char*readable_float_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk){
	return readable_int_units(buf,len,val,units,blk)
}
#else
const char*readable_float_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk){
	int unit=0;
	double v;
	if(!buf||len<=0||!units)return NULL;
	memzero(buf,len);
	if(val==0)return strncpy(buf,"0",len-1);
	while((val>=blk*blk)&&units[unit+1])val/=blk,unit++;
	v=(double)val;
	if(val>blk&&units[unit+1])v/=blk,unit++;
	snprintf(buf,len-1,"%.2lf %s",v,units[unit]);
	return buf;
}
#endif
