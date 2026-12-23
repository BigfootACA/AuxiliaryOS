/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-test-model.h"
#include<sys/window.h>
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

void pointer_test_trail_add_start(
	pointer_test_trail*trail,int32_t x,int32_t y,bool down,bool start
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
	point->x=x,point->y=y,point->down=down,point->break_before=start;
}

void pointer_test_trail_add(
	pointer_test_trail*trail,int32_t x,int32_t y,bool down
){
	pointer_test_trail_add_start(trail,x,y,down,false);
}

bool pointer_test_trail_event(
	pointer_test_trail*trail,const struct window_event*event,
	bool*source_changed,int32_t*x,int32_t*y,bool*down,bool*start
){
	const struct window_event_input*input;
	bool changed=false;
	if(source_changed)*source_changed=false;
	if(x)*x=0;
	if(y)*y=0;
	if(down)*down=false;
	if(start)*start=false;
	if(!trail||!event)return false;
	input=&event->input;
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		if(!trail->down)return false;
		if(x)*x=trail->x;
		if(y)*y=trail->y;
		return true;
	}
	if(event->type>=WINDOW_EVENT_POINTER_ENTER&&
	   event->type<=WINDOW_EVENT_TOUCH_CANCEL){
		changed=pointer_test_trail_source(trail,
			(event->flags&WINDOW_EVENT_HAS_SOURCE)!=0,input->source_kind,
			input->source_bustype,input->source_vendor,input->source_product,
			input->source_version);
		if(changed)trail->down=false;
	}
	if(source_changed)*source_changed=changed;
	switch(event->type){
	case WINDOW_EVENT_POINTER_BUTTON:
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		if(down)*down=input->input_value!=0;
		break;
	case WINDOW_EVENT_POINTER_MOTION:
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		if(down)*down=trail->down;
		break;
	case WINDOW_EVENT_POINTER_CANCEL:
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		break;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(input->slot)return false;
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		if(down)*down=true;
		break;
	case WINDOW_EVENT_TOUCH_MOTION:
		if(input->slot||!trail->down)return false;
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		if(down)*down=true;
		break;
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(input->slot||!trail->down)return false;
		if(x)*x=(int32_t)input->local_x;
		if(y)*y=(int32_t)input->local_y;
		break;
	default:
		return false;
	}
	if(start)*start=changed;
	return true;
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
