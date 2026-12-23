/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-test-model.h"
#include<stdio.h>
#include<string.h>

void pointer_test_trail_init(pointer_test_trail*trail){
	if(trail)memset(trail,0,sizeof(*trail));
}

void pointer_test_trail_reset(pointer_test_trail*trail){
	if(!trail)return;
	trail->first=0;
	trail->count=0;
	trail->known=false;
	trail->source_known=false;
	trail->x=0;
	trail->y=0;
	trail->down=false;
}

bool pointer_test_trail_source(
	pointer_test_trail*trail,bool known,uint32_t kind,uint16_t bus,
	uint16_t vendor,uint16_t product,uint16_t version
){
	bool changed;
	if(!trail)return false;
	changed=trail->source_known!=known||(known&&(
		trail->source_kind!=kind||trail->source_bus!=bus||
		trail->source_vendor!=vendor||trail->source_product!=product||
		trail->source_version!=version));
	trail->source_known=known;
	trail->source_kind=kind,trail->source_bus=bus;
	trail->source_vendor=vendor,trail->source_product=product;
	trail->source_version=version;
	return changed;
}

const char*pointer_test_identity_note(void){
	return "Devices with identical bus, vendor, product and version cannot be distinguished.";
}

void pointer_test_trail_add(
	pointer_test_trail*trail,int32_t x,int32_t y,bool down
){
	pointer_test_point*point;
	if(!trail)return;
	trail->known=true;
	trail->x=x,trail->y=y,trail->down=down;
	if(trail->count==POINTER_TEST_POINTS){
		trail->first=(trail->first+1U)%POINTER_TEST_POINTS;
		trail->count--;
	}
	point=&trail->points[(trail->first+trail->count++)%POINTER_TEST_POINTS];
	point->x=x,point->y=y,point->down=down;
}

const pointer_test_point*pointer_test_trail_at(
	const pointer_test_trail*trail,size_t index
){
	if(!trail||index>=trail->count)return NULL;
	return &trail->points[(trail->first+index)%POINTER_TEST_POINTS];
}

void pointer_test_status(
	const pointer_test_trail*trail,char*text,size_t length
){
	if(!text||!length)return;
	if(!trail||!trail->known){
		snprintf(text,length,"DEV:-,STAT:WAITING,X:-,Y:-");
		return;
	}
	if(trail->source_known)
		snprintf(text,length,"DEV:%u/%04x:%04x:%04x:%04x,STAT:%s,X:%d,Y:%d",
			trail->source_kind,trail->source_bus,trail->source_vendor,
			trail->source_product,trail->source_version,
			trail->down?"PRESSED":"RELEASE",trail->x,trail->y);
	else snprintf(text,length,"DEV:-,STAT:%s,X:%d,Y:%d",
		trail->down?"PRESSED":"RELEASE",trail->x,trail->y);
}
